#include <map>
#include <windows.h>
#include <algorithm>
#include <cstring>
#include <cstdint>
#include <utility>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_body.h"
#include "vr_body_match.h"
#include "vr_punch_feel.h"   // 07/12 (spidy0712)
#include "vr_melee_ai.h"      // 07/12 (npcfrente0712)
#include "vr_body_slots.h"
#include "vr_body_tracking.h"
#include "vr_holsters8.h"
#include "vr_vis_holsters.h"
#include "vr_scope.h"
#include "vr_fsr.h"
#include "vr_gun_rattle.h"
#include "vr_fsr2.h"   // 05/12 quality round: vrFsr2SetHostSharpness
#include "vr_openvr_backend.h"
#include "vr_system.h"
#include "vr_openxr_backend.h"
#include "vr_game_addresses.h"
#include "vr_game_memory.h"
#include "vr_net.h"
#include "vr_net_chat.h"
#include "vr_host_panel.h"
#include "vr_hand_fingers.h"
#include "vr_options_menu.h"
#include "vr_seated_stand.h"   // 06/12 (Jogar: sentado / em pé)
#include "vr_ride_comfort.h"
#include "vr_game_settings.h"
#include "vr_game_ini.h"
#include "vr_thermal.h"
#include "vr_controller_pad.h"
#include "vr_drivables.h"
#include "vr_framegen.h"   // 08/12 (fgfix0812): vrFrameGenTemporalLens

#include <cmath>
#include <cstdio>
#include <iterator>

namespace dxvk {

  // 24/11: d3d9.vrSinglePass, live (vr_render_passes.cpp)
  void vrSinglePassSet(bool on, const char* by);
  bool vrSinglePassOn();

  // 14/11: 'BT: Dispensar' needs a second press within 4 s (d3d9.vrTitanDismissConfirm); when it was first pressed
  bool     g_titanDismissConfirm = true;
  uint64_t g_titanDismissArmed   = 0;

  void vrSetTitanDismissConfirm(bool on) {
    g_titanDismissConfirm = on;
    Logger::info(on ? "VR: Titan: 'BT: Dispensar' asks for a second press within 4 s (d3d9.vrTitanDismissConfirm)"
                    : "VR: Titan: 'BT: Dispensar' dismisses at once, as before 14/11 (d3d9.vrTitanDismissConfirm=False)");
  }

  namespace {

    // The page's own bit in the options' masks. The game uses 0x01 to 0x40
    // for its pages and the main menu, and a few higher bits for its
    // confirmation lists.
    constexpr uint32_t PageMask = 0x4000;

    // UserOption types: 0 toggles and wraps around from the last value,
    // 2 is a slider with a position per value
    constexpr int32_t  ToggleType   = 0;
    constexpr uint32_t ToggleValues = 2;
    constexpr int32_t  SliderType   = 2;

    // Space between the arrows of a toggle, the same as the game's toggles
    // with long value names
    constexpr uint32_t ArrowSpacing = 0x55;

    // The game keeps these pointers and never frees them
    // 28/10 (user: in Brazilian Portuguese): the page's words in the game's own code page (Windows-1252), as its
    // own Portuguese words are
    constexpr char PageText[]       = "VR";
    constexpr char ConsoleText[]    = "Console";
    constexpr char TurnText[]       = "Giro";
    constexpr char TurnSnapText[]   = "Por passos";
    constexpr char TurnSmoothText[] = "Suave";
    constexpr char SpeedText[]      = "Velocidade do giro suave";
    constexpr char PipBoySizeText[] = "Tamanho do Pip-Boy";
    constexpr char ScopeTintText[]  = "Visão da luneta";
    constexpr const char* ScopeTintNames[VrScopeTintCount] = { "Normal", "Visão noturna", "Azul", "Âmbar" };
    // 05/12 (user: the Drivables' green marking for sniper scopes; vr_thermal_heat.cpp)
    constexpr char ScopeMarkText[]  = "Luneta: visão noturna / marcação";
    constexpr const char* ScopeMarkNames[VrScopeMarkCount] = { "Desligado", "Noturna + marcação verde", "Térmica + marcação" };
    // 05/12 (MODWVR add-on night-vision, OUR view; vr_thermal.cpp): its on / off (this session) and its picture; the binoculars' marking
    constexpr char NightVisionText[]      = "Visão noturna";
    constexpr const char* NightVisionOnNames[2] = { "Desligada", "Ligada" };
    constexpr char NightVisionModeText[]  = "Visão noturna: imagem";
    constexpr const char* NightVisionModeNames[VrNightVisionModeCount] = { "Verde + marcação", "Térmica (branco quente)", "Térmica (preto quente)" };
    constexpr char BinocularMarkText[]    = "Binóculo: visão noturna / marcação";
    constexpr char RenderScaleText[] = "Resolu\xE7\xE3o (ao reabrir)";
    constexpr uint32_t RenderScalePercents[] = { 50, 60, 70, 75, 80, 85, 90, 95, 100, 105, 110, 120, 130, 140, 150 };
    constexpr char FsrSharpnessText[] = "Nitidez FSR";
    constexpr const char* FsrSharpnessNames[VrFsrSharpnessSteps] = { "Desligado", "0.25", "0.5", "0.75", "1.0", "1.15", "1.3" };
    // 18/11: the final picture's sharpening (FSR 1's RCAS as before, or AMD CAS) and CAS's strength
    constexpr char SharpenModeText[] = "Nitidez";
    constexpr const char* SharpenModeNames[VrSharpenModeCount] = { "Desligado", "FSR (RCAS)", "CAS" };
    constexpr char CasStrengthText[] = "For\xE7" "a do CAS";
    // 19/11: the upscaler (FSR temporal: no MSAA, the drawn size by its quality), from the next start of the game
    constexpr char UpscalerText[] = "Upscaler (ao reabrir)";
    constexpr const char* UpscalerNames[3] = { "FSR 1 (atual)", "FSR temporal 2", "FSR 3.1" };
    constexpr char TemporalQualityText[] = "Qualidade temporal (ao reabrir)";
    constexpr const char* TemporalQualityNames[VrTemporalQualitySteps] = { "Qualidade 67%", "Equilibrado 59%", "Desempenho 50%" };
    // 19/11: FSR 3.1's rows
    constexpr const char* OnOffNames3[2] = { "Desligado", "Ligado" };
    constexpr char Fsr3TabImage[] = "Imagem (FSR 3.1)";
    // 19/11: FSR 1's (FSR 3.1 off): one tab, the resolution as a percentage of the area as MODWVR's
    constexpr char Fsr1TabImage[] = "Imagem";
    constexpr char Fsr1AntiAliasText[] = "Anti-serrilhado (ao reabrir)";
    constexpr const char* Fsr1AntiAliasNames[VrAntiAliasingSteps] = { "MSAA 4x", "MSAA 2x", "SMAA", "Desligado" };
    constexpr char Fsr1AreaText[] = "Resolu\xE7\xE3o (% da \xE1rea, como o MODWVR; ao reabrir)";
    constexpr char Fsr3MsaaText[] = "MSAA com FSR 3.1 (ao reabrir)";
    constexpr const char* Fsr3MsaaNames[3] = { "Desligado", "2x", "4x" };
    constexpr char Fsr3AreaText[] = "Resolu\xE7\xE3o FSR 3.1 (ao reabrir)";
    constexpr char Fsr3QualityText[] = "FSR 3.1: modo (ao reabrir)";
    constexpr const char* Fsr3QualityNames[VrFsr3QualitySteps] = { "Nativo AA 100%", "Qualidade 67%", "Equilibrado 59%", "Desempenho 50%", "Ultra desempenho 33%" };
    constexpr char Fsr3SharpenText[] = "FSR 3.1: nitidez";
    constexpr char Fsr3SharpnessText[] = "FSR 3.1: for\xE7" "a da nitidez";
    constexpr const char* Fsr3SharpnessNames[VrFsr3SharpnessSteps] = { "0", "0.1", "0.2", "0.3", "0.4", "0.5", "0.6", "0.7", "0.8", "0.9", "1.0" };
    constexpr char Fsr3MipBiasText[] = "FSR 3.1: mip bias (ao reabrir)";
    constexpr const char* Fsr3MipBiasNames[VrFsr3MipBiasSteps] = { "Auto (AMD)", "-0.5", "-1", "-1.5", "-2", "0" };
    constexpr char Fsr3ReactiveText[] = "FSR 3.1: reativo perto";
    constexpr const char* Fsr3ReactiveNames[VrFsr3ReactiveSteps] = { "Desligado", "0.5", "0.9" };
    constexpr char Fsr3NearText[] = "FSR 3.1: dist\xE2ncia perto";
    constexpr const char* Fsr3NearNames[VrFsr3NearSteps] = { "0.5 m", "1 m", "1.5 m" };
    constexpr char Fsr3JitterText[] = "FSR 3.1: jitter";
    constexpr char Fsr3VelocityText[] = "FSR 3.1: fator de velocidade";
    constexpr const char* Fsr3VelocityNames[VrFsr3VelocitySteps] = { "0", "0.25", "0.5", "0.75", "1.0" };
    constexpr char Fsr3ResetText[] = "FSR 3.1: zerar ao pular";
    constexpr char Fsr3ExtraCasText[] = "Nitidez extra (CAS)";
    constexpr const char* Fsr3ExtraCasNames[VrFsr3ExtraCasSteps] = { "Desligado", "0.25", "0.5", "0.75", "1.0" };
    constexpr char Fsr3SoftAlphaText[] = "Folhagem/grades suaves";
    constexpr char Fsr3CleanDotsText[] = "Limpar pontos pretos";
    constexpr char Fsr3HandMotionText[] = "M\xE3os/arma com movimento";
    constexpr char Fsr3TransparencyText[] = "Reativo de part\xEDculas/\xE1gua";
    constexpr const char* Fsr3TransparencyNames[VrFsr3TransparencySteps] = { "Desligado", "Fraco", "M\xE9" "dio", "Forte" };
    constexpr const char* CasStrengthNames[VrCasStrengthSteps] = { "0.25", "0.5", "0.75", "1.0" };
    constexpr char FsrContrastText[]  = "Contraste FSR";
    constexpr const char* FsrContrastNames[VrFsrContrastSteps] = { "Desligado", "-0.5", "-1", "-1.5", "-2", "-3", "-4" };
    constexpr char ColourCoolText[] = "Menos amarelo";
    constexpr char FogLevelText[] = "Neblina (fora)";
    constexpr const char* FogLevelNames[VrFogSteps] = { "Normal", "Um pouco menos", "Metade", "Pouca", "Nenhuma" };
    constexpr const char* ColourCoolNames[VrColourCoolSteps] = { "Desligado", "Pouco", "Algum", "Mais", "Muito", "Máximo" };
    constexpr char ColourSaturationText[] = "Cor";
    constexpr char BodyBehindText[] = "Corpo atrás dos olhos";
    constexpr char ViewAboveText[] = "Visão acima do corpo";
    constexpr const char* ViewAboveNames[VrViewAboveSteps] = { "-10 cm", "-8 cm", "-6 cm", "-4 cm", "-2 cm", "0 cm", "2 cm", "4 cm", "6 cm", "8 cm", "10 cm", "12 cm", "14 cm", "16 cm", "18 cm", "20 cm",
      "22 cm", "24 cm", "26 cm", "28 cm", "30 cm", "32 cm", "34 cm", "36 cm", "38 cm", "40 cm" };
    constexpr const char* BodyBehindNames[VrBodyBehindSteps] = { "0 cm", "4 cm", "8 cm", "12 cm", "16 cm", "20 cm", "24 cm", "28 cm", "32 cm" };
    constexpr const char* ColourSaturationNames[VrColourSaturationSteps] = { "90%", "Do jogo", "115%", "130%", "145%", "160%", "180%" };
    constexpr char ReloadText[]     = "Recarga manual";
    constexpr char ReloadOffText[]  = "Desligado";
    constexpr char ReloadOnText[]   = "Ligado";
    constexpr char MeleeTiltText[] = "Inclinação corpo a corpo";
    constexpr const char* MeleeTiltNames[VrMeleeTiltSteps] = { "Do jogo", "15", "30", "45", "60", "75", "90" };
    constexpr char SneakText[]      = "Agachar";
    constexpr char SneakButtonText[] = "Clique do analógico";
    constexpr char SneakCrouchText[] = "Agachar de verdade";
    constexpr char SneakSeatedText[] = "Sentado: analógico direito";

    // 28/10 (as LIME's): the players' bodies
    constexpr char ProfileText[]     = "Jogador";
    constexpr const char* ProfileNames[VrProfileCount] = { "1", "2", "3", "4" };
    constexpr char CalibrateText[]   = "Calibrar altura e bra\xE7os";
    constexpr char CalibrateGoText[] = "Come\xE7""ar";
    constexpr char AimAngleText[]    = "\xC2ngulo da mira";
    constexpr const char* AimAngleNames[VrAimAngleSteps] = { "-20\xB0", "-15\xB0", "-10\xB0", "-5\xB0", "0\xB0",
      "5\xB0", "10\xB0", "15\xB0", "20\xB0", "25\xB0", "30\xB0" };
    constexpr char WorldSizeText[]   = "Tamanho do mundo";
    constexpr const char* WorldSizeNames[VrWorldSizeSteps] = { "90%", "95%", "100%", "105%", "110%", "115%" };
    constexpr char SeatedDepthText[] = "Agachar sentado: fundura";
    constexpr char LivePipBoyText[]  = "Pip-Boy aberto";
    constexpr char LivePipBoyPausedText[] = "Pausa o jogo";
    constexpr char LivePipBoyLiveText[]   = "Mundo continua";
    constexpr char PipBoyFrontText[]      = "Tela do Pip-Boy";
    constexpr char PipBoyFrontWristText[] = "No pulso";
    constexpr char PipBoyFrontAheadText[] = "Na frente";
    // 30/10
    constexpr char GripEditText[]         = "Ajustar pentes";
    constexpr char GripEditOffText[]      = "Desligado";
    constexpr char GripEditOnText[]       = "Ligado";
    // 31/10
    constexpr char MeleeEditText[]        = "Ajustar armas brancas";
    constexpr char HoldEditText[]         = "Ajustar pegada em NPC";
    constexpr const char* SeatedDepthNames[VrSeatedDepthSteps] = { "Do jogo", "15 cm", "30 cm", "45 cm", "60 cm" };

    // One name per size of VrPipBoyScaleSteps, from the game's size up
    constexpr const char* PipBoySizeNames[VrPipBoyScaleSteps] = {
      "Normal", "125%", "150%", "175%", "200%" };

    using AppendFn   = int   (__fastcall*)(void* array, void* unused, void** option);
    using HeapFn     = void* (__cdecl*)(size_t size);
    using OptionCtorFn = void* (__thiscall*)(void* self, const char* text, void (__cdecl* callback)(), uint32_t mask);
    using UserOptionCallback = void (__cdecl*)(void* option);
    // A toggle's value names follow, one pointer per setting; a slider has none
    using UserOptionCtorFn = void* (__cdecl*)(void* self, const char* text, UserOptionCallback callback,
      uint32_t mask, int32_t type, uint32_t count, uint32_t spacing, ...);
    using PopulateFn = void (__thiscall*)(void* menu, uint32_t mask);
    using SetEnabledFn = void (__thiscall*)(void* list, bool enabled);
    using GetFloatFn = float (__thiscall*)(void* tile, int32_t trait);
    using SetFloatFn = void (__thiscall*)(void* tile, int32_t trait, float value, bool propagate);
    using AddTraitFn = int32_t (__cdecl*)(const char* name, int32_t id);
    using ListInitFn = void* (__thiscall*)(void* list, void* tile, const char* itemTemplate);
    using IsForModesFn = bool (__thiscall*)(void* option, uint32_t modes);
    using IsInStartMenuFn = bool (__cdecl*)();

    VrOptions                    g_options;

    bool vrMenuEnglish() {
      // Not chosen yet: as Windows speaks
      if (g_options.language > 1)
        return PRIMARYLANGID(GetUserDefaultUILanguage()) != LANG_PORTUGUESE;

      return g_options.language == 1;
    }
    VrOptionsMenu::ChangedFn     g_onChanged;
    VrOptionsMenu::ConsoleFn     g_onConsole;
    void*                        g_consoleOption = nullptr;

    uint8_t* startMenu() {
      return *reinterpret_cast<uint8_t* const*>(VrGame::StartMenuGlobal);
    }


    // The entry in the Settings list: the same steps as the game's entries
    // for its own pages, with the page's mask
    void __cdecl choosePage() {
      uint8_t* menu = startMenu();

      if (!menu)
        return;

      reinterpret_cast<SetEnabledFn>(VrGame::SetListEnabled)(menu + VrGame::StartMenuSettingsList, false);
      reinterpret_cast<PopulateFn>(VrGame::PopulateOptions)(menu, PageMask);

      // Showing a page ends by placing it with a value per page, which the
      // game only knows for its own pages
      void* tile = *reinterpret_cast<void**>(menu + VrGame::StartMenuTile);

      if (!tile)
        return;

      float center = reinterpret_cast<GetFloatFn>(VrGame::TileGetFloat)(tile, int32_t(VrGame::PageCenterTraitGameplay));
      int32_t trait = reinterpret_cast<AddTraitFn>(VrGame::AddUserTrait)(VrGame::CenterXTraitName, -1);

      if (trait != INT32_MIN)
        reinterpret_cast<SetFloatFn>(VrGame::TileSetFloat)(tile, trait, center, true);
    }


    // The callbacks of the options are called by the game twice: when the
    // options are initialised from their settings, which is when they
    // set their value, and when the player changes one
    bool optionsInitialised() {
      uint8_t* menu = startMenu();

      return menu
        && (*reinterpret_cast<const uint32_t*>(menu + VrGame::StartMenuFlags) & VrGame::StartMenuOptionsInitialised);
    }


    uint32_t& optionValue(void* option) {
      return *reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(option) + VrGame::UserOptionValue);
    }


    uint32_t& optionDefault(void* option) {
      return *reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(option) + VrGame::UserOptionDefaultValue);
    }


    void notifyChanged() {
      if (g_onChanged)
        g_onChanged(g_options);
    }


    // The Console entry of the Settings list. The game disabled the list
    // before calling this, as before opening one of its pages; the
    // console opens over the list instead, which stays usable.
    void __cdecl chooseConsole() {
      uint8_t* menu = startMenu();

      if (menu)
        reinterpret_cast<SetEnabledFn>(VrGame::SetListEnabled)(menu + VrGame::StartMenuSettingsList, true);

      if (g_onConsole)
        g_onConsole();
    }


    void __cdecl onTurnChanged(void* option) {
      if (!optionsInitialised()) {
        optionValue(option)   = g_options.smoothTurn ? 1u : 0u;
        optionDefault(option) = 0u;
        return;
      }

      bool smooth = optionValue(option) != 0;

      if (smooth == g_options.smoothTurn)
        return;

      g_options.smoothTurn = smooth;
      notifyChanged();
    }


    void __cdecl onSpeedChanged(void* option) {
      if (!optionsInitialised()) {
        optionValue(option)   = vrSmoothTurnSpeedToStep(g_options.smoothTurnSpeed);
        optionDefault(option) = vrSmoothTurnSpeedToStep(VrOptions::DefaultSmoothTurnSpeed);
        return;
      }

      float speed = vrSmoothTurnStepToSpeed(optionValue(option));

      // The options can hold a speed between two positions, which stays
      // until the player moves the slider
      if (vrSmoothTurnSpeedToStep(g_options.smoothTurnSpeed) == optionValue(option))
        return;

      g_options.smoothTurnSpeed = speed;
      notifyChanged();
    }


    void __cdecl onSneakChanged(void* option) {
      if (!optionsInitialised()) {
        optionValue(option)   = g_options.seated ? 2u : g_options.physicalSneak ? 1u : 0u;
        optionDefault(option) = 0u;
        return;
      }

      // 28/10: the stick's click, the real crouch, or seated (the right stick held down)
      uint32_t choice = std::min(optionValue(option), 2u);
      bool physical = choice == 1;
      bool seated   = choice == 2;

      if (physical == g_options.physicalSneak && seated == g_options.seated)
        return;

      g_options.physicalSneak = physical;
      g_options.seated        = seated;
      notifyChanged();
    }


    VrOptions::Profile& profile() {
      return g_options.profiles[std::min(g_options.profile, VrProfileCount - 1)];
    }


    // 28/10: the player playing (each one's body, aim angle and world size; the page shows the new one's when opened
    // again)
    void __cdecl onProfileChanged(void* option) {
      if (!optionsInitialised()) {
        optionValue(option)   = std::min(g_options.profile, VrProfileCount - 1);
        optionDefault(option) = 0u;
        return;
      }

      uint32_t index = std::min(optionValue(option), VrProfileCount - 1);

      if (index == g_options.profile)
        return;

      g_options.profile = index;
      notifyChanged();
    }


    // 28/10: both values "Comecar": any change starts it
    void __cdecl onCalibrateChanged(void* option) {
      if (!optionsInitialised()) {
        optionValue(option)   = 0u;
        optionDefault(option) = 0u;
        return;
      }

      vrRequestCalibration();
    }


    // 01/12 (user: "Fov Render 90% did not appear"; MODWVR 1.2's rows are on the game's Settings > VR page): the same rows on ours, live
    void __cdecl onFovRenderChanged(void* option) {
      if (!optionsInitialised()) {
        optionValue(option)   = uint32_t(std::clamp(vrFsrFovRender() / 5, 0, 20));
        optionDefault(option) = 0u;
        return;
      }

      int32_t pct = int32_t(std::min(optionValue(option), 20u)) * 5;

      if (pct != vrFsrFovRender()) {
        vrFsrSetFovRender(pct, "the game's Settings > VR page");
        Logger::info(str::format("VR: Settings > VR: Fov Render ", pct, "% (saved in vr_options.ini)"));
        g_options.fovRender = pct;   // 05/12 night (perf-0512): saved
        notifyChanged();
      }
    }

    bool openXrBackend() {
      return VrSystem::get() && std::strcmp(VrSystem::get()->backend().name(), "OpenXR") == 0;
    }

    bool frameGenOn() {
      return openXrBackend() ? vrOpenXrFrameGen() : vrFrameGenVirtualGenerate();
    }

    void frameGenSet(bool on, const char* by) {
      // 05/12 stage 1b: not with the external upscaler (its depth and picture do not match the generator yet)
      // 08/12 (fgfix0812): since fgfsr4-0812 they do (d3d9.vrFrameGenTemporalLens: the generator reads each eye through the upscaler's
      // lens); the 0014 log: 'Frame Gen' turned off from the menu could never be turned on again (26 REFUSED). Refused only with that key off.
      if (on && vrGameIniUpscalerHost() > 0 && !vrFrameGenTemporalLens()) {
        Logger::warn(str::format("VR: Frame Gen row: REFUSED (", by, "): the 'Upscaler externo' is on - Frame Gen does not work with it yet"));
        return;
      }

      if (openXrBackend()) {
        vrSetOpenXrFrameGen(on, by);
        g_options.frameGen = on ? 1 : 0;   // 06/12: saved (vr_options.ini FrameGen=), both rows show it
        Logger::info(str::format("VR: Frame Gen row: the OpenXR frame gen ", on ? "ON" : "off", " (", by, "; saved in vr_options.ini as FrameGen=", on ? 1 : 0, ")"));
      } else {
        vrSetFrameGenVirtualGenerate(on, by);
      }
    }

    void __cdecl onFrameGenChanged(void* option) {
      if (!optionsInitialised()) {
        optionValue(option)   = frameGenOn() ? 1u : 0u;
        optionDefault(option) = 0u;
        return;
      }

      // 02/12: the OpenXR backend's frame gen (with OpenVR, the layer's V2 as before)
      bool on = optionValue(option) != 0;

      if (on != frameGenOn()) {
        frameGenSet(on, "the game's Settings > VR page");
        notifyChanged();   // 06/12: saved
        Logger::info(str::format("VR: Settings > VR: Frame Gen ", on ? "On" : "Off"));
      }
    }

    void __cdecl onCameraTrackingChanged(void* option) {
      if (!optionsInitialised()) {
        optionValue(option)   = vrBodyCameraTracking() ? 1u : 0u;
        optionDefault(option) = 0u;
        return;
      }

      bool on = optionValue(option) != 0;

      if (on != vrBodyCameraTracking()) {
        vrSetBodyCameraTracking(on, "the game's Settings > VR page");
        g_options.cameraTracking = on ? 1 : 0;   // 05/12 night (perf-0512): saved in vr_options.ini
        notifyChanged();
        Logger::info(str::format("VR: Settings > VR: Camera Tracking ", on ? "On" : "Off"));
      }
    }

    void __cdecl onBodyTurnChanged(void* option) {
      if (!optionsInitialised()) {
        optionValue(option)   = vrBodyTurnModwvr() ? 1u : 0u;
        optionDefault(option) = 0u;
        return;
      }

      bool on = optionValue(option) != 0;

      if (on != vrBodyTurnModwvr()) {
        vrSetBodyTurnModwvr(on, "the game's Settings > VR page");
        g_options.bodyTurn = on ? 1 : 0;   // 05/12 night (perf-0512): saved in vr_options.ini
        notifyChanged();
        Logger::info(str::format("VR: Settings > VR: torso turn (MODWVR) ", on ? "On" : "Off"));
      }
    }

    // 02/12: real hand tracking (controllers put down) and the Touch's thumbrest, for the session (d3d9.vrHandTracking / d3d9.vrThumbrestTouch)
    void __cdecl onHandTrackingChanged(void* option) {
      if (!optionsInitialised()) {
        optionValue(option)   = vrHandTrackingOn() ? 1u : 0u;
        optionDefault(option) = 1u;
        return;
      }

      bool on = optionValue(option) != 0;

      if (on != vrHandTrackingOn())
        vrSetHandTrackingOn(on, "the game's Settings > VR page");
        g_options.handTracking = on ? 1 : 0;   // 05/12 night (perf-0512): saved in vr_options.ini
        notifyChanged();
    }

    void __cdecl onThumbrestChanged(void* option) {
      if (!optionsInitialised()) {
        optionValue(option)   = vrThumbrestTouchOn() ? 1u : 0u;
        optionDefault(option) = 1u;
        return;
      }

      bool on = optionValue(option) != 0;

      if (on != vrThumbrestTouchOn())
        vrSetThumbrestTouchOn(on, "the game's Settings > VR page");
        g_options.thumbrest = on ? 1 : 0;   // 05/12 night (perf-0512): saved in vr_options.ini
        notifyChanged();
    }

    void __cdecl onLegStepsChanged(void* option) {
      if (!optionsInitialised()) {
        optionValue(option)   = vrBodyLegSteps() ? 1u : 0u;
        optionDefault(option) = 0u;
        return;
      }

      bool on = optionValue(option) != 0;

      if (on != vrBodyLegSteps()) {
        vrSetBodyLegSteps(on, "the game's Settings > VR page");
        g_options.legSteps = on ? 1 : 0;   // 05/12 night (perf-0512): saved in vr_options.ini
        notifyChanged();
        Logger::info(str::format("VR: Settings > VR: leg steps (MODWVR) ", on ? "On" : "Off"));
      }
    }


    // Creates a user option and adds it to the game's list
    const char* gamePageText(const char* text);

    template<typename... Names>
    void* appendUserOption(const char* text, UserOptionCallback callback, int32_t type,
        uint32_t count, uint32_t spacing, Names... names) {
      void* memory = reinterpret_cast<HeapFn>(VrGame::HeapAllocate)(VrGame::UserOptionSize);

      if (!memory)
        return nullptr;

      void* option = reinterpret_cast<UserOptionCtorFn>(VrGame::UserOptionConstruct)(
        memory, gamePageText(text), callback, PageMask, type, count, spacing, gamePageText(names)...);

      reinterpret_cast<AppendFn>(VrGame::OptionArrayAppend)(
        reinterpret_cast<void*>(VrGame::UserOptionArray), nullptr, &option);
      return option;
    }


    void appendPage(void* optionArray);

  }


  void VrOptionsMenu::setCalibration(float eyeHeight, float shoulderHeight, float span) {
    VrOptions::Profile& player = profile();
    player.calibrated     = true;

    // 29/10: taken seated (no eyes given), a standing calibration's eyes kept
    if (eyeHeight > 0.0f) {
      player.eyeHeight      = eyeHeight;
      player.shoulderHeight = shoulderHeight;
    }

    player.span           = span;
    Logger::info(str::format("VR: Player ", g_options.profile + 1, " calibrated"));
    notifyChanged();
  }


  void VrOptionsMenu::setSeated(bool seated) {
    if (seated == g_options.seated)
      return;

    g_options.seated = seated;
    Logger::info(seated ? "VR: Posture: seated (the head's height), the right stick crouches"
                        : "VR: Posture: standing (the head's height), crouching as chosen");
    notifyChanged();
  }


  bool VrOptionsMenu::seated() {
    return g_options.seated;
  }


  namespace {

    void appendPage(void* optionArray) {
      auto append = reinterpret_cast<AppendFn>(VrGame::OptionArrayAppend);
      auto allocate = reinterpret_cast<HeapFn>(VrGame::HeapAllocate);

      void* optionMemory = allocate(VrGame::OptionSize);

      if (!optionMemory)
        return;

      void* option = reinterpret_cast<OptionCtorFn>(VrGame::OptionConstruct)(
        optionMemory, PageText, &choosePage, VrGame::OptionMaskSettingsList);

      append(optionArray, nullptr, &option);

      void* consoleMemory = allocate(VrGame::OptionSize);

      if (consoleMemory) {
        void* console = reinterpret_cast<OptionCtorFn>(VrGame::OptionConstruct)(
          consoleMemory, ConsoleText, &chooseConsole, VrGame::OptionMaskSettingsList);

        append(optionArray, nullptr, &console);
        g_consoleOption = console;
      }

      // The page lists its options in the order they are added
      // 12/11 tidy: only turning, crouching, the player and the calibration; the rest is in the quick menu (Y+B)
      appendUserOption(TurnText, &onTurnChanged, ToggleType, ToggleValues, ArrowSpacing,
        TurnSnapText, TurnSmoothText);
      appendUserOption(SpeedText, &onSpeedChanged, SliderType, VrSmoothTurnSpeedSteps, 0);
      appendUserOption(SneakText, &onSneakChanged, ToggleType, 3u, ArrowSpacing,
        SneakButtonText, SneakCrouchText, SneakSeatedText);
      appendUserOption(ProfileText, &onProfileChanged, ToggleType, VrProfileCount, ArrowSpacing,
        ProfileNames[0], ProfileNames[1], ProfileNames[2], ProfileNames[3]);
      appendUserOption(CalibrateText, &onCalibrateChanged, ToggleType, ToggleValues, ArrowSpacing,
        CalibrateGoText, CalibrateGoText);
      // 01/12 (MODWVR 1.2's VR Settings rows, the same names and values)
      bool rows = appendUserOption("Fov Render", &onFovRenderChanged, SliderType, 21u, 0) != nullptr;
      rows = appendUserOption("Frame Gen", &onFrameGenChanged, ToggleType, ToggleValues, ArrowSpacing, "Off", "On") != nullptr && rows;
      rows = appendUserOption("Camera Tracking", &onCameraTrackingChanged, ToggleType, ToggleValues, ArrowSpacing, "Off", "On") != nullptr && rows;
      rows = appendUserOption("Torso turn (MODWVR)", &onBodyTurnChanged, ToggleType, ToggleValues, ArrowSpacing, "Off", "On") != nullptr && rows;
      rows = appendUserOption("Leg steps (MODWVR)", &onLegStepsChanged, ToggleType, ToggleValues, ArrowSpacing, "Off", "On") != nullptr && rows;
      // 02/12: the hand tracking's two switches (Portuguese / English as the menu's language)
      bool handRows = appendUserOption(u8"Rastreio de dedos", &onHandTrackingChanged, ToggleType, ToggleValues, ArrowSpacing, GripEditOffText, GripEditOnText) != nullptr;
      handRows = appendUserOption(u8"Polegar no apoio", &onThumbrestChanged, ToggleType, ToggleValues, ArrowSpacing, GripEditOffText, GripEditOnText) != nullptr && handRows;
      Logger::info(handRows ? "VR: Settings > VR: the rows Rastreio de dedos (hand tracking) and Polegar no apoio (thumbrest) added"
                            : "VR: Settings > VR: a hand tracking row could not be added");
      Logger::info(rows ? "VR: Settings > VR: the rows Fov Render (0-100 by 5), Frame Gen, Camera Tracking, Torso turn (MODWVR) and Leg steps (MODWVR) added (MODWVR 1.2's page)"
                        : "VR: Settings > VR: one of the MODWVR 1.2 rows could not be added");
    }


    // Replaces the call that adds the Controls entry to the Settings list:
    // adds it, then the VR entry and its options, and the Console entry
    int __fastcall appendControlsEntry(void* optionArray, void* unused, void** option) {
      int index = reinterpret_cast<AppendFn>(VrGame::OptionArrayAppend)(optionArray, nullptr, option);
      appendPage(optionArray);
      return index;
    }


    // The console is only opened in game: the main menu has no world to
    // draw its terminal in. StartMenu::_Create sets the menu's in-game
    // flag before it fills its lists.
    bool showsConsoleEntry() {
      return !reinterpret_cast<IsInStartMenuFn>(VrGame::IsInStartMenu)();
    }


    // Replaces the call that tells whether an option goes in the Settings
    // list, to leave the Console entry out of the main menu's
    bool __fastcall isSettingsEntry(void* option, void* unused, uint32_t modes) {
      if (option == g_consoleOption && !showsConsoleEntry())
        return false;

      return reinterpret_cast<IsForModesFn>(VrGame::OptionIsForModes)(option, modes);
    }


    // Number of entries of the Settings list, the game's and the fork's
    uint32_t settingsEntryCount() {
      auto array = reinterpret_cast<const uint8_t*>(VrGame::OptionArray);
      auto options = *reinterpret_cast<uint8_t* const* const*>(array + VrGame::OptionArrayData);
      uint32_t count = *reinterpret_cast<const uint32_t*>(array + VrGame::OptionArrayCount);
      uint32_t entries = 0;

      for (uint32_t i = 0; i < count; i++) {
        if (options[i] && (*reinterpret_cast<const uint32_t*>(options[i] + VrGame::OptionMask) & VrGame::OptionMaskSettingsList)
         && (options[i] != g_consoleOption || showsConsoleEntry()))
          entries += 1;
      }

      return entries;
    }


    // Replaces the call that sets up the Settings list box: the list takes
    // its height from the number of visible items when its first entry is
    // added, and start_menu.xml leaves room for five, so the entries after
    // the fifth would be cut off
    void* __fastcall initSettingsList(void* list, void* unused, void* tile, const char* itemTemplate) {
      void* result = reinterpret_cast<ListInitFn>(VrGame::ListBoxInitialize)(list, tile, itemTemplate);

      if (!tile)
        return result;

      int32_t trait = reinterpret_cast<AddTraitFn>(VrGame::AddUserTrait)(VrGame::VisibleItemsTraitName, -1);

      if (trait == INT32_MIN)
        return result;

      float visible = reinterpret_cast<GetFloatFn>(VrGame::TileGetFloat)(tile, trait);
      float entries = float(settingsEntryCount());

      if (entries > visible)
        reinterpret_cast<SetFloatFn>(VrGame::TileSetFloat)(tile, trait, entries, true);

      return result;
    }


    bool supported() {
      return VrGameMemory::matches(VrGame::OptionConstruct,
          VrGame::OptionConstructPrologue, sizeof(VrGame::OptionConstructPrologue))
        && VrGameMemory::matches(VrGame::UserOptionConstruct,
          VrGame::UserOptionConstructPrologue, sizeof(VrGame::UserOptionConstructPrologue))
        && VrGameMemory::matches(VrGame::PopulateOptions,
          VrGame::PopulateOptionsPrologue, sizeof(VrGame::PopulateOptionsPrologue))
        && VrGameMemory::matches(VrGame::OptionArrayAppend,
          VrGame::OptionArrayAppendPrologue, sizeof(VrGame::OptionArrayAppendPrologue))
        && VrGameMemory::matches(VrGame::SetListEnabled,
          VrGame::SetListEnabledPrologue, sizeof(VrGame::SetListEnabledPrologue))
        && VrGameMemory::matches(VrGame::TileGetFloat,
          VrGame::TileGetFloatPrologue, sizeof(VrGame::TileGetFloatPrologue))
        && VrGameMemory::matches(VrGame::TileSetFloat,
          VrGame::TileSetFloatPrologue, sizeof(VrGame::TileSetFloatPrologue))
        && VrGameMemory::matches(VrGame::AddUserTrait,
          VrGame::AddUserTraitPrologue, sizeof(VrGame::AddUserTraitPrologue))
        && VrGameMemory::matches(VrGame::HeapAllocate,
          VrGame::HeapAllocatePrologue, sizeof(VrGame::HeapAllocatePrologue))
        && VrGameMemory::matches(VrGame::ListBoxInitialize,
          VrGame::ListBoxInitializePrologue, sizeof(VrGame::ListBoxInitializePrologue))
        && VrGameMemory::matches(VrGame::OptionIsForModes,
          VrGame::OptionIsForModesPrologue, sizeof(VrGame::OptionIsForModesPrologue))
        && VrGameMemory::matches(VrGame::IsInStartMenu,
          VrGame::IsInStartMenuPrologue, sizeof(VrGame::IsInStartMenuPrologue))
        && VrGameMemory::readable(VrGame::StartMenuGlobal, sizeof(uintptr_t));
    }

  }


  bool VrOptionsMenu::install(const VrOptions& options, ChangedFn onChanged, ConsoleFn onConsole) {
    if (!supported()) {
      Logger::warn("VR: The options page is not available, the executable is not the supported version");
      return false;
    }

    g_options   = options;
    g_onChanged = std::move(onChanged);
    g_onConsole = std::move(onConsole);

    if (!VrGameMemory::redirectCall(VrGame::ControlsOptionAppendCallSite,
        VrGame::OptionArrayAppend, reinterpret_cast<const void*>(&appendControlsEntry))) {
      Logger::warn("VR: The options page is not available, the settings list was not hooked");
      return false;
    }

    if (!VrGameMemory::redirectCall(VrGame::SettingsListInitCallSite,
        VrGame::ListBoxInitialize, reinterpret_cast<const void*>(&initSettingsList)))
      Logger::warn("VR: The Settings list keeps its height, its last entries may be cut off");

    if (!VrGameMemory::redirectCall(VrGame::SettingsEntryModesCallSite,
        VrGame::OptionIsForModes, reinterpret_cast<const void*>(&isSettingsEntry)))
      Logger::warn("VR: The Console entry is also shown in the main menu's Settings list");

    Logger::info("VR: Added the VR page to the Settings menu");
    return true;
  }


  namespace {

    // The source's UTF-8 letters in the game's code page (Windows-1252), the panel's font's
    std::string codePage(const char* text) {
      std::string out;

      for (const unsigned char* p = reinterpret_cast<const unsigned char*>(text); *p; p++) {
        if ((p[0] & 0xE0) == 0xC0 && (p[1] & 0xC0) == 0x80) {
          out += char(((p[0] & 0x1F) << 6) | (p[1] & 0x3F));
          p++;
        } else {
          out += char(*p);
        }
      }

      return out;
    }

    // 06/11 (user: the VR menu in English too, the player choosing)
    const std::string* englishFor(const char* text) {
      static const std::map<std::string, std::string> words = [] {
        static const struct { const char* portuguese; const char* english; } Table[] = {
          { u8"Geral", "General" },
          { u8"Ajustes", "Adjust" },
          { u8"Veículos", "Vehicles" },
          { u8"Motos do Drivables: ajuda na curva", "Drivables bikes: turn assist" },
          { u8"Conforto no veículo", "Vehicle comfort" },
          { u8"3ª pessoa: câmera preguiçosa", "3rd person: lazy camera" },
          { u8"3ª pessoa: folga da câmera", "3rd person: camera dead zone" },
          { u8"Horizonte nivelado: carros e motos", "Level horizon: cars and bikes" },
          { u8"Horizonte nivelado: aeronaves", "Level horizon: aircraft" },
          { u8"3ª pessoa: moldura fixa", "3rd person: rest frame" },
          { u8"Desempenho no veículo", "Performance in vehicles" },
          { u8"3ª pessoa: modo da câmera", "3rd person: camera mode" },
          { u8"Antigo (segue o carro)", "Old (follows the car)" },
          { u8"Suave (rumo da viagem)", "Smooth (travel heading)" },
          { u8"Reposiciona (câmera parada)", "Reposition (still camera)" },
          { u8"3ª pessoa: escurecer ao girar", "3rd person: darken while turning" },
          { u8"1ª pessoa: suavizar o giro", "1st person: smooth the turns" },
          { u8"1ª pessoa: escurecer ao girar", "1st person: darken while turning" },
          { u8"3ª pessoa: suavizar o giro", "3rd person: smooth the turns" },
          { u8"Por passos", "By steps" },
          { u8"Passos: ângulo", "Steps: angle" },
          { u8"Passos: piscar", "Steps: blink" },
          { u8"Sem giro (câmera não vira)", "No turn (the camera never turns)" },
          { u8"Presa (poste atrás do carro)", "Rigid (a pole behind the car)" },
          { u8"Presa suave (rumo pela cabeça)", "Rigid, smooth (heading by your head)" },
          { u8"1ª pessoa: amortecer balanço", "1st person: absorb the sway" },
          { u8"Veículo: compensar quadros repetidos", "Vehicle: correct repeated frames" },
          { u8"Invertido (teste)", "Inverted (test)" },
          { u8"Ritmo fixo", "Fixed cadence" },
          { u8"Leve", "Light" },
          { u8"Forte", "Strong" },
          { u8"Warthog: modelo", "Warthog: model" },
          { u8"Carro da Barbie (1956)", "Barbie car (1956)" },
          { u8"Testes", "Tests" },
          { u8"Sangue na tela", "Blood on the screen" },
          { u8"Sangue estilo MODWVR", "MODWVR-style blood" },
          { u8"Gotas de sangue", "Blood drops" },
          { u8"Alta", "High" },
          { u8"M\u00E9dia", "Medium" },
          { u8"Baixa", "Low" },
          { u8"Desligadas", "Off" },
          { u8"Troca de arma", "Weapon swap" },
          { u8"Coronhada", "Gun bash" },
          { u8"Defesa com a arma", "Gun parry" },
          { u8"Rastreio de dedos", "Finger tracking" },
          { u8"Polegar no apoio", "Thumbrest touch" },
          { u8"Roleta", "Wheel" },
          { u8"Deitar", "Lie down" },
          { u8"Controles: não esperar o VD", "Controls: don't wait for VD" },
          { u8"Deitado: altura da câmera", "Lying: the view's height" },
          { u8"Deitado: câmera p/ frente/trás", "Lying: the view ahead/back" },
          { u8"Deitado: velocidade das pernas", "Lying: the legs' pace" },
          { u8"Deitado: pernas de lado ao andar", "Lying: the legs aside when moving" },
          { u8"Analógico (1º agacha, 2º deita)", "Stick (1st crouches, 2nd lies)" },
          { u8"De verdade (corpo rastreado)", "For real (body tracked)" },
          { u8"Os dois", "Both" },
          { u8"Voz no co-op", "Co-op voice" },
          { u8"Abrir o Pip-Boy", "Open the Pip-Boy" },
          { u8"Controles do Pip-Boy aberto", "Open Pip-Boy controls" },
          { u8"Menus: travar eixo do analógico", "Menus: lock the stick's axis" },
          { u8"Sempre", "Always" },
          { u8"Só com a mão direita perto", "Only with the right hand near" },
          { u8"Ao olhar para ele", "By looking at it" },
          { u8"Ao virar o pulso", "By raising the wrist" },
          { u8"Tela fechada", "Closed screen" },
          { u8"Apagada", "Dark" },
          { u8"Última imagem", "Last picture" },
          { u8"Pip-Boy sempre ligado (teste)", "Pip-Boy always on (test)" },
          { u8"Amigo pode me puxar", "Friend may pull me" },
          { u8"Nome em cima do outro", "Name over the other player" },
          { u8"Tela de salas", "Rooms screen" },
          { u8"Abrir (aponte e gatilho)", "Open (point and trigger)" },
          { u8"Chat de texto", "Text chat" },
          { u8"Sala: jogadores e controles", "Room: players and controls" },
          { u8"Dar item", "Give item" },
          { u8"Abrir", "Open" },
          { u8"Sim", "Yes" },
          { u8"Não", "No" },
          { u8"Ligada", "On" },
          { u8"Microfone: sensibilidade", "Microphone: sensitivity" },
          { u8"Alta", "High" },
          { u8"Média", "Medium" },
          { u8"Baixa", "Low" },
          { u8"Vertibird: modelo", "Vertibird: model" },
          { u8"Original (XRE)", "Original (XRE)" },
          { u8"MCassador escura", "MCassador dark" },
          { u8"MCassador clássica", "MCassador classic" },
          { u8"MCassador X-17", "MCassador X-17" },
          { u8"MCassador Branca", "MCassador White" },
          { u8"Falcão branco", "Falcão white" },
          { u8"Falcão mata", "Falcão woodland" },
          { u8"Falcão urbano", "Falcão urban" },
          { u8"Vertibird: cockpit", "Vertibird: cockpit" },
          { u8"Atual", "Current" },
          { u8"BT: Seguir", "BT: Follow" },
          { u8"BT: Ficar aqui", "BT: Stay here" },
          { u8"BT: Dispensar", "BT: Dismiss" },
          { u8"BT: Comandos (roda)", "BT: Commands (wheel)" },
          { u8"Abrir a roda", "Open the wheel" },
          { u8"Armadura atômica", "Power armor" },
          { u8"Sair (fica em pé atrás)", "Get out (it stands behind)" },
          { u8"Nenhuma vestida", "None worn" },
          { u8"Saindo...", "Getting out..." },
          // 06/12: the power armour's weight (vrPowerArmorWeight)
          { u8"Armadura: sem dano de queda", "Power armor: no fall damage" },
          { u8"Armadura: impacto no pouso", "Power armor: landing impact" },
          { u8"Armadura: vibração dos passos", "Power armor: step rumble" },
          { u8"Armadura: painel", "Power armor: dashboard" },
          { u8"Armadura: altura do painel", "Power armor: dashboard height" },
          { u8"Armadura: tamanho do painel", "Power armor: dashboard size" },
          { u8"Capacete: interior", "Helmet: inside" },
          { u8"Capacete: vidro", "Helmet: glass" },
          { u8"Capacete: tamanho", "Helmet: size" },
          { u8"Capacete: frente / trás", "Helmet: forward / back" },
          { u8"Capacete: altura", "Helmet: height" },
          { u8"Capacete: limites do olhar", "Helmet: look limits" },
          { u8"Capacete: inércia", "Helmet: inertia" },
          { u8"Capacete: modelo", "Helmet: model" },
          { u8"Automático (pelo capacete)", "Automatic (by the helmet)" },
          { u8"Enclave (limpo)", "Enclave (clean)" },
          { u8"Escolher", "Choose" },
          { u8"Sem BT perto", "No BT nearby" },
          { u8"Pilotando", "Piloting" },
          { u8"Vigias redondas", "Round portholes" },
          { u8"Piloto de teste (NPC)", "Test pilot (NPC)" },
          { u8"Sozinho, quando você decolar", "By himself, when you take off" },
          { u8"Pousar e descer", "Land and get out" },
          { u8"Decolar e voar", "Take off and fly" },
          { u8"Duelo", "Duel" },
          { u8"Vertibird: voo livre (loop e giro)", "Vertibird: free flight (loops and rolls)" },
          { u8"Paraquedas: visão", "Parachute: view" },
          { u8"1ª pessoa", "First person" },
          { u8"3ª pessoa", "Third person" },
          { u8"Desligada", "Off" },
          { u8"No NPC", "On the NPC" },
          { u8"Na bala", "On the bullet" },
          { u8"Zoom no alvo", "Zoom on the target" },
          { u8"Sorteada", "Random" },
          { u8"Movimento", "Movement" },
          { u8"Corpo", "Body" },
          // 14/11 (user: "I can't turn off the spheres I don't want"): the holsters and the places on the body
          { u8"Coldres", "Holsters" },
          { u8"Lugares do corpo", "Body places" },
          { u8"Esferas roxas", "Purple spheres" },
          { u8"Só ao mexer", "Only when moving" },
          { u8"Sempre", "Always" },
          { u8"Nunca", "Never" },
          { u8"Coldre 1", "Holster 1" }, { u8"Coldre 2", "Holster 2" }, { u8"Coldre 3", "Holster 3" }, { u8"Coldre 4", "Holster 4" },
          { u8"Coldre 5", "Holster 5" }, { u8"Coldre 6", "Holster 6" }, { u8"Coldre 7", "Holster 7" }, { u8"Coldre 8", "Holster 8" },
          { u8"Quadril esquerdo", "Left hip" },
          { u8"Quadril direito", "Right hip" },
          { u8"Pescoço (estimulante)", "Neck (stimpak)" },
          { u8"Bolsa de munição", "Ammo pouch" },
          // 07/12 (Visible Holsters written again): its tab
          { u8"Armas no corpo", "Weapons on the body" },
          { u8"Armas", "Weapons" },
          // 08/12 (menu0812): the tabs by theme
          { u8"Imagem e FPS", "Image and FPS" },
          { u8"Armadura", "Power armor" },
          { u8"Armas de fogo", "Firearms" },
          { u8"Corpo a corpo", "Melee" },
          { u8"Visão e lanterna", "Night vision and light" },
          { u8"Visual", "Visuals" },
          { u8"Câmera lenta", "Slow motion" },
          { u8"Desligado", "Off" },
          { u8"Ligado", "On" },
          { u8"Giro", "Turning" },
          { u8"Por passos", "Snap" },
          { u8"Suave", "Smooth" },
          { u8"Velocidade do giro suave", "Smooth turn speed" },
          { u8"Tamanho do Pip-Boy", "Pip-Boy size" },
          { u8"Visão da luneta", "Scope view" },
          { u8"Luneta: visão noturna / marcação", "Scope: night vision / marking" },
          { u8"Noturna + marcação verde", "Night vision + green marks" },
          { u8"Térmica + marcação", "Thermal + marks" },
          { u8"Visão noturna", "Night vision" },
          { u8"Visão noturna: imagem", "Night vision: picture" },
          { u8"Verde + marcação", "Green + marks" },
          { u8"Térmica (branco quente)", "Thermal (white hot)" },
          { u8"Térmica (preto quente)", "Thermal (black hot)" },
          { u8"Binóculo: visão noturna / marcação", "Binoculars: night vision / marking" },
          { u8"Azul", "Blue" },
          { u8"Âmbar", "Amber" },
          { u8"Resolução (ao reabrir)", "Resolution (on restart)" },
          { u8"Nitidez FSR", "FSR sharpness" },
          { u8"Contraste FSR", "FSR contrast" },
          { u8"Nitidez", "Sharpening" },
          { u8"Força do CAS", "CAS strength" },
          { u8"Upscaler (ao reabrir)", "Upscaler (on restart)" },
          { u8"Resolução FSR 3.1 (ao reabrir)", "FSR 3.1 resolution (on restart)" },
          { u8"Imagem (FSR 3.1)", "Image (FSR 3.1)" },
          { u8"Imagem", "Image" },
          { u8"Anti-serrilhado (ao reabrir)", "Anti-aliasing (on restart)" },
          { u8"Resolução (% da área, como o MODWVR; ao reabrir)", "Resolution (% of the area, as MODWVR; on restart)" },
          { u8"MSAA com FSR 3.1 (ao reabrir)", "MSAA with FSR 3.1 (on restart)" },
          { u8"FSR 3.1: modo (ao reabrir)", "FSR 3.1: mode (on restart)" },
          { u8"Nativo AA 100%", "Native AA 100%" },
          { u8"Ultra desempenho 33%", "Ultra performance 33%" },
          { u8"FSR 3.1: nitidez", "FSR 3.1: sharpening" },
          { u8"FSR 3.1: força da nitidez", "FSR 3.1: sharpness" },
          { u8"FSR 3.1: mip bias (ao reabrir)", "FSR 3.1: mip bias (on restart)" },
          { u8"FSR 3.1: reativo perto", "FSR 3.1: near reactive" },
          { u8"FSR 3.1: distância perto", "FSR 3.1: near distance" },
          { u8"FSR 3.1: jitter", "FSR 3.1: jitter" },
          { u8"FSR 3.1: fator de velocidade", "FSR 3.1: velocity factor" },
          { u8"FSR 3.1: zerar ao pular", "FSR 3.1: reset on jumps" },
          { u8"Nitidez extra (CAS)", "Extra sharpening (CAS)" },
          { u8"Imagem: como o MODWVR (FSR 4)", "Image: like MODWVR (FSR 4)" },   // 08/12 (fsr4-0812)
          { u8"Imagem MODWVR: resolução (ao reabrir)", "MODWVR image: resolution (on restart)" },
          { u8"Imagem MODWVR: qualidade (ao reabrir)", "MODWVR image: quality (on restart)" },
          { u8"Ligado (ao reabrir)", "On (on restart)" },
          { u8"Qualidade (1,5)", "Quality (1.5)" },
          { u8"Equilibrado (1,7)", "Balanced (1.7)" },
          { u8"Desempenho (2,0)", "Performance (2.0)" },
          { u8"Folhagem/grades suaves", "Soft foliage/fences" },
          { u8"Limpar pontos pretos", "Clean black dots" },
          { u8"Mãos/arma com movimento", "Hands/gun with motion" },
          { u8"Reativo de partículas/água", "Particles/water reactive" },
          { u8"Fraco", "Weak" },
          { u8"Médio", "Medium" },
          { u8"Forte", "Strong" },
          { u8"FSR 1 (atual)", "FSR 1 (current)" },
          { u8"Qualidade temporal (ao reabrir)", "Temporal quality (on restart)" },
          { u8"Qualidade 67%", "Quality 67%" },
          { u8"Equilibrado 59%", "Balanced 59%" },
          { u8"Desempenho 50%", "Performance 50%" },
          { u8"Menos amarelo", "Less yellow" },
          { u8"Pouco", "A little" },
          { u8"Algum", "Some" },
          { u8"Mais", "More" },
          { u8"Muito", "Much" },
          { u8"Máximo", "Most" },
          { u8"Cor", "Colour" },
          { u8"Do jogo", "Game's" },
          { u8"Corpo atrás dos olhos", "Body behind the eyes" },
          { u8"Visão acima do corpo", "View above the body" },
          { u8"Cabine do Vertibird", "Vertibird's cabin" },
          { u8"Recarga manual", "Manual reload" },
          { u8"Inclinação corpo a corpo", "Melee tilt" },
          { u8"Agachar", "Crouch" },
          { u8"Clique do analógico", "Stick click" },
          { u8"Agachar de verdade", "Real crouch" },
          { u8"Sentado: analógico direito", "Seated: right stick" },
          { u8"Jogador", "Player" },
          { u8"Calibrar altura e braços", "Calibrate height and arms" },
          { u8"Começar", "Start" },
          { u8"Ângulo da mira", "Aim angle" },
          { u8"Tamanho do mundo", "World size" },
          { u8"Agachar sentado: fundura", "Seated crouch: depth" },
          { u8"Pip-Boy aberto", "Pip-Boy open" },
          { u8"Pausa o jogo", "Pauses the game" },
          { u8"Mundo continua", "World goes on" },
          { u8"Tela do Pip-Boy", "Pip-Boy screen" },
          { u8"No pulso", "On the wrist" },
          { u8"Na frente", "In front" },
          { u8"Ajustar pentes", "Adjust magazines" },
          { u8"Ajustar posição do Pip-Boy", "Adjust the Pip-Boy's place" },
          { u8"Posição do Pip-Boy: padrão deste modelo", "Pip-Boy's place: this model's default" },
          { u8"Voltar ao padrão", "Put it back" },
          { u8"Este Pip-Boy fica", "This Pip-Boy goes" },
          { u8"Automático (config do mod)", "Automatic (the mod's config)" },
          { u8"No pulso", "On the wrist" },
          { u8"Na mão (cintura)", "In the hand (belt)" },
          { u8"Trocar Pip-Boy", "Switch Pip-Boy" },
          { u8"(nenhum encontrado)", "(none found)" },
          { u8" (atual)", " (worn)" },
          { u8"Ajustar armas brancas", "Adjust melee weapons" },
          { u8"Ajustar pegada em NPC", "Adjust NPC holds" },
          { u8"Dano corpo a corpo", "Melee damage" },
          { u8"Câmera do último tiro", "Last shot camera" },
          { u8"Câmera lenta: modo", "Slow motion: mode" },
          { u8"Nossa", "Ours" },
          { u8"Igual ao add-on", "As the add-on" },
          { u8"Pulso (Wrist Boy)", "Wrist (Wrist Boy)" },
          { u8"Câmera lenta no pulso", "Slow motion at the wrist" },
          { u8"Câmera lenta: botão", "Slow motion: button" },
          { u8"Analógico direito", "Right stick click" },
          { u8"B direito (pulo no analógico direito)", "Right B (jump on the right stick click)" },
          { u8"Barulho da arma ao sacudir", "Gun rattle when shaken" },
          { u8"Estabilizar armas na m\u00E3o", "Steady guns in the hands" },
          { u8"Calibração 1 de 2: fique em pé, reto, olhando para frente, com os braços para baixo. Fique parado até o anel encher.", "Calibration 1 of 2: stand up straight, looking ahead, arms down. Stay still until the ring fills." },
          { u8"Calibração 2 de 2: abra os braços para os lados, bem retos, na altura dos ombros. Fique parado até o anel encher.", "Calibration 2 of 2: open your arms to the sides, straight, at shoulder height. Stay still until the ring fills." },
          { u8"Calibração: ligue os dois controles e deixe o óculos ver a sua cabeça.", "Calibration: turn both controllers on and let the headset see your head." },
          { u8"Pulando a introdução...", "Skipping the intro..." },
          { u8"Segure o grip direito por 6 segundos para pular a introdução.", "Hold the right grip for 6 seconds to skip the intro." },
          { u8"Cabeça", "Head" },
          { u8"Braço Esquerdo", "Left Arm" },
          { u8"Braço Direito", "Right Arm" },
          { u8"Mão Esquerda", "Left Hand" },
          { u8"Mão Direita", "Right Hand" },
          { u8"Pé Esquerdo", "Left Foot" },
          { u8"Pé Direito", "Right Foot" },
        };
        std::map<std::string, std::string> out;

        for (const auto& w : Table)
          out[codePage(w.portuguese)] = w.english;

        return out;
      }();

      auto found = words.find(codePage(text));
      return found == words.end() ? nullptr : &found->second;
    }

    std::string page(const char* text) {
      return vrMenuEnglish() && englishFor(text) ? *englishFor(text) : codePage(text);
    }

    const char* gamePageText(const char* text) {
      const std::string* english = vrMenuEnglish() ? englishFor(text) : nullptr;
      return english ? english->c_str() : text;
    }

    std::vector<std::string> names(const char* const* list, uint32_t count) {
      std::vector<std::string> out;

      for (uint32_t i = 0; i < count; i++)
        out.push_back(page(list[i]));

      return out;
    }

    std::vector<std::string> offOn() {
      return { page(GripEditOffText), page(GripEditOnText) };
    }

  }


  std::string vrMenuWords(const char* portuguese) {
    return page(portuguese);
  }


  const char* vrMenuWordsKept(const char* portuguese) {
    return gamePageText(portuguese);
  }


  float vrRenderScaleInUse();   // vr_system.cpp
  std::string vrStatsAreaEstimate(uint32_t percent);   // vr_stats.cpp (05/12 round 8)
  bool  vrRecommendedEye(uint32_t& width, uint32_t& height);   // vr_system.cpp
  bool  vrSubmitFullSizeWanted();   // vr_system.cpp (27/11, d3d9.vrSubmitFullSize)


  bool vrOptionsMenuEnglish() {
    return vrMenuEnglish();
  }


  uint32_t vrOptionsVertibirdCabin() {
    return g_options.vertibirdCabin;
  }


  bool vrOptionsVertibirdFree() {
    return g_options.vertibirdFree;
  }


  // 05/12: the personal helicopters (12 the Little Bird, 13 the Apache) exist only on the user's PC (MO2's 'FNVVR Helis PESSOAL (NAO
  // PUBLICAR)'): their NIFs looked for once in Data (MO2's virtual Data too); without them the model is the Vertibird and no row shows them
  bool vrOptionsVertibirdModelPresent(uint32_t model) {
    if (model < 12)
      return true;

    if (model > 14)   // 05/12: 14 the personal VTOL jet
      return false;

    static int known[3] = { -1, -1, -1 };
    int& k = known[model - 12];

    if (k < 0) {
      char exe[MAX_PATH] = { };
      GetModuleFileNameA(nullptr, exe, MAX_PATH);
      std::string dir = exe;
      size_t slash = dir.find_last_of("\\/");
      dir = slash == std::string::npos ? std::string() : dir.substr(0, slash + 1);
      bool ok = true;

      for (const char* path : { vrOptionsVertibirdAirframeOf(model), vrOptionsVertibirdCockpitOf(model, 0) }) {
        DWORD at = GetFileAttributesA((dir + "Data\\" + path).c_str());
        ok = ok && at != INVALID_FILE_ATTRIBUTES && !(at & FILE_ATTRIBUTE_DIRECTORY);
      }

      k = ok ? 1 : 0;
      Logger::info(str::format("VR: Aircraft: personal helicopter ", model, model == 12 ? " (Little Bird)" : model == 13 ? " (Apache)" : " (the VTOL jet)", ok ? ": its files found" : ": its files NOT in Data (the Vertibird instead, no menu row)"));
    }

    return k == 1;
  }


  uint32_t vrOptionsVertibirdModel() {
    return g_options.vertibirdModel >= 12 && !vrOptionsVertibirdModelPresent(g_options.vertibirdModel) ? 0u : g_options.vertibirdModel;
  }


  // 05/12 build A: the helicopters' rows as chosen (-1 = never chosen): 0 the personal 12/13's flight, 1 their stick in the hands,
  // 2 the stick sensitivity (%), 3 the nose inverted
  int32_t vrOptionsHeliChoice(uint32_t which) {
    switch (which) {
      case 0:  return g_options.heliFlightModel;
      case 1:  return g_options.heliStickFlying;
      case 2:  return g_options.heliSensitivity;
      case 3:  return g_options.heliInvertPitch;
      case 4:  return g_options.heliAutoLevel;   // 05/12 A2
      case 5:  return g_options.heliHudSize;     // 05/12 C
      case 6:  return g_options.heliHudDrop;
      case 7:  return g_options.heliGunSim;        // 05/12 guns
      case 8:  return g_options.heliGunSpread;
      case 9:  return g_options.heliGunSplash;
      case 10: return g_options.heliCannonBlast;
      case 11: return g_options.heliRocketShrink;
      case 12: return g_options.heliGunSpeed;       // 06/12
      default: return -1;
    }
  }


  // 05/12: the personal jet's rows as chosen (-1 = never chosen: dxvk.conf's d3d9.vrJet*): 0 the stick and throttle in the hands,
  // 1 the stick sensitivity (%), 2 the nose inverted, 3 the automatic VTOL
  int32_t vrOptionsJetChoice(uint32_t which) {
    switch (which) {
      case 0:  return g_options.jetStickFlying;
      case 1:  return g_options.jetSensitivity;
      case 2:  return g_options.jetInvertPitch;
      case 3:  return g_options.jetAutoVtol;
      case 4:  return g_options.jetArcade;    // 05/12 jet B
      case 5:  return g_options.jetHud;
      case 6:  return g_options.jetHudSize;
      case 7:  return g_options.jetHudDrop;
      default: return -1;
    }
  }

  // 05/12 B: the personal tanks' rows as chosen (-1 = never chosen: dxvk.conf's d3d9.vrOwnTank*): 0 aim, 1 stick mode, 2 third person,
  // 3 the next seat's button, 4 the crew dies, 5 the HUD's size, 6 its height, 7 the HUD on (vr_own_tank.cpp's vrOwnTankSetting)
  int32_t vrOptionsTankChoice(uint32_t which) {
    switch (which) {
      case 0:  return g_options.tankAim;
      case 1:  return g_options.tankStickMode;
      case 2:  return g_options.tankThird;
      case 3:  return g_options.tankSeatButton;
      case 4:  return g_options.tankCrewDies;
      case 5:  return g_options.tankHudSize;
      case 6:  return g_options.tankHudDrop;
      case 7:  return g_options.tankHud;
      case 8:  return g_options.tankSeatHeight;   // 05/12 C
      case 9:  return g_options.tankFireAligned;  // 05/12 D
      case 10: return g_options.tankHideBody;
      case 11: return g_options.tankStickSpeed;   // 05/12 E
      case 12: return g_options.tankRightStick;   // 06/12
      case 13: return g_options.tankBlastRadius;
      case 14: return g_options.tankBlastDamage;
      default: return -1;
    }
  }

  int32_t vrOwnTankKey(uint32_t which);

  // 05/12 E (vr_own_tank.cpp: the right stick in a tank turns smoothly or by steps as the player's own turning)
  bool vrOptionsSmoothTurn() {
    return g_options.smoothTurn;
  }

  bool vrJetStickFlyingKey();
  int32_t vrJetSensitivityKey();
  bool vrJetInvertPitchKey();
  bool vrJetAutoVtolKey();
  bool vrJetArcadeKey();
  bool vrJetHudKey();
  int32_t vrJetHudSizeKey();
  int32_t vrJetHudDropKey();

  int32_t vrAircraftHeliFlightModelKey();
  int32_t vrAircraftHeliAutoLevelKey();
  bool  vrAircraftHeliGunSimKey();   // 05/12 guns
  float vrAircraftHeliGunSpreadKey();
  float vrAircraftHeliGunSplashKey();
  float vrAircraftHeliCannonBlastKey();
  bool  vrAircraftHeliRocketShrinkKey();
  int32_t vrAircraftHeliGunSpeedKey();   // 06/12
  bool vrAircraftHeliStickFlyingKey();
  float vrAircraftHeliSensitivity();
  bool vrAircraftHeliInvertPitch();
  int32_t vrAircraftHeliHudSizeKey();
  int32_t vrAircraftHeliHudDropKey();


  // 03/12 (vr_ride_comfort.cpp): the vehicle comfort rows as chosen in the menu (-1 = never chosen: dxvk.conf's d3d9.vrRide* keys rule)
  int32_t vrOptionsRideChoice(uint32_t which) {
    switch (which) {
      case 0:  return g_options.rideLazyChase;
      case 1:  return g_options.rideLazyRadius;
      case 2:  return g_options.rideHorizonGround;
      case 3:  return g_options.rideHorizonAir;
      case 4:  return g_options.rideRestFrame;
      case 5:  return g_options.ridePerf;
      case 6:  return g_options.rideCameraMode;
      case 7:  return g_options.rideChaseVignette;
      case 8:  return g_options.rideReproject;
      case 9:  return g_options.rideCadence;
      case 10: return g_options.rideFirstYaw;        // 04/12 e
      case 11: return g_options.rideFirstVignette;
      case 12: return g_options.rideChaseYaw;
      case 13: return g_options.rideStepDeg;         // 04/12 f
      case 14: return g_options.rideStepBlink;
      case 15: return g_options.rideFirstSway;       // 04/12 g
      default: return -1;
    }
  }


  // 05/12 (vr_game_settings.cpp): the MODWVR game profile's rows as chosen in the menu (-1 = never chosen: dxvk.conf's d3d9.vrModwvr*)
  int32_t vrOptionsModwvrGameChoice(uint32_t item) {
    return item < 5 ? g_options.modwvrGame[item] : -1;
  }


  // 06/12 round 15 (perf-0512): 'Sombras de personagens' (vr_game_settings.cpp applies it live)
  int32_t vrOptionsActorShadows() {
    return g_options.actorShadows;
  }


  // 06/12 round 19 (perf-0512): 'Aeronaves: alcance dos objetos' (vr_ride_comfort.cpp)
  int32_t vrOptionsAircraftReach() {
    return g_options.aircraftReach;
  }


  uint32_t vrOptionsPlaneIndex() {
    return g_options.planeModel;
  }


  float vrOptionsPlaneSize() {
    // 21/11: the user's own sizes, fixed (no longer in the menu)
    switch (g_options.planeModel) {
      case 5:  return 1.15f;  // 22/11: the Junkers F13 (exported at its real size; as the SF.260)
      case 4:  return 1.15f;  // the SF.260 (21/11: real size, then 1.15, user: "a bit bigger")
      case 3:  return 1.0f;   // the biplane exported at its size
      case 2:  return 1.35f;  // the Maule
      default: return 1.20f;  // the Stearman
    }
  }


  float vrOptionsPlaneEyeForward() {
    // measured (fnvvr-aviao medir_cabine.py): the Stearman's seat back 0.03-0.05 m behind its eye point, its cushion 0.05-0.25 m ahead
    return g_options.planeModel >= 2 ? 0.08f : 0.28f;   // 21/11: +8 cm each (the pilot further forward in his seat)
  }


  bool vrOptionsPlaneIsStearman() {
    return g_options.planeModel != 2 && g_options.planeModel != 3 && g_options.planeModel != 4 && g_options.planeModel != 5;
  }


  float vrOptionsPlaneWheelBelow() {
    // measured on the models (C:\\src\\fnvvr-aviao): the Stearman's wheels 2.12 m under its front seat's eyes, the Maule's 1.753 m
    return g_options.planeModel == 5 ? 165.1f : g_options.planeModel == 4 ? 125.2f : g_options.planeModel == 3 ? 188.1f : g_options.planeModel == 2 ? 123.4f : 147.9f;   // the light models (20/11); the biplane (21/11)
  }


  float vrOptionsPlaneSeatDepth() {
    // the seat (and floor) under the eyes as modelled: the Stearman's front seat ~0.70 m, the Maule's left seat 0.73 m
    switch (g_options.planeModel) {
      case 5:  return 0.70f;
      case 4:  return 0.70f;
      case 3:  return 0.72f;
      case 2:  return 0.73f;
      default: return 0.70f;
    }
  }


  float vrOptionsPlaneLift() {
    // 21/11: the user's own cabin heights, fixed (no longer in the menu)
    switch (g_options.planeModel) {
      case 5:  return 0.0f;
      case 4:  return 0.0f;
      case 3:  return 0.0f;
      case 2:  return 0.0f;    // the Maule
      default: return -0.10f;  // the Stearman
    }
  }


  const char* vrOptionsPlaneModelOf(uint32_t model) {
    // 20/11 later: the P-51 itself no longer offered (0, from an older options file, is the Stearman)
    return model == 5 ? "Meshes\\FNVVR\\Aviao\\JunkersVR.nif"
         : model == 4 ? "Meshes\\FNVVR\\Aviao\\SF260VR.nif"
         : model == 3 ? "Meshes\\FNVVR\\Aviao\\BiplanoVR.nif"
         : model == 2 ? "Meshes\\FNVVR\\Aviao\\MauleVR.nif" : "Meshes\\FNVVR\\Aviao\\StearmanVR.nif";
  }

  const char* vrOptionsCarModelPath() {
    return g_options.carModel == 2 ? "Meshes\\FNVVR\\Carro\\BuggyVR.nif"
         : g_options.carModel == 1 ? "Meshes\\FNVVR\\Carro\\CarroBarbieVR.nif" : nullptr;
  }

  uint32_t vrOptionsCarModelIndex() {
    return std::min(g_options.carModel, 2u);
  }

  // 30/11 (the vehicle menu, vr_vehicle_menu.cpp): a model row set as the VR menu sets it (and saved the same way): 0 the car
  // (Warthog: modelo 0-2), 1 the plane (PlaneModel 1-5), 2 the Vertibird (0-11)
  void vrOptionsSetVehicleModel(uint32_t kind, uint32_t model) {
    if (kind == 0)
      g_options.carModel = std::min(model, 2u);
    else if (kind == 1)
      g_options.planeModel = std::clamp(model, 1u, 5u);
    else
      g_options.vertibirdModel = std::min(model, 14u);   // 05/12: 12/13 the personal helicopters, 14 the jet

    notifyChanged();
  }

  const char* vrOptionsPlaneModel() {
    return vrOptionsPlaneModelOf(g_options.planeModel);
  }


  uint32_t vrOptionsVertibirdCockpitChoice() {
    return g_options.vertibirdCockpit;
  }


  const char* vrOptionsVertibirdCockpitOf(uint32_t model, uint32_t cockpit) {
    switch (model) {
      case 5:  return "Meshes\\XRocket\\FNVVR\\CabinFalcao.nif";
      case 6:  return "Meshes\\XRocket\\FNVVR\\CabinFalcao_mata.nif";
      case 7:  return "Meshes\\XRocket\\FNVVR\\CabinFalcao_urbana.nif";
      case 8:  return "Meshes\\XRocket\\FNVVR\\CabinGazelle.nif";
      case 9:  return "Meshes\\XRocket\\FNVVR\\CabinAlouette.nif";
      case 10: return "Meshes\\XRocket\\FNVVR\\CabinTrotter.nif";
      case 11: return "Meshes\\XRocket\\FNVVR\\CabinShark.nif";
      case 12: return "Meshes\\XRocket\\FNVVR\\CabinLittleBird.nif";   // 05/12: personal
      case 13: return "Meshes\\XRocket\\FNVVR\\CabinApache.nif";
      case 14: return "Meshes\\XRocket\\FNVVR\\CabinJatoVTOL.nif";   // 05/12: the personal jet
      default: break;
    }

    return cockpit == 1 ? "Meshes\\XRocket\\FNVVR\\CabinPorts.nif" : "Meshes\\XRocket\\FNVVR\\CabinVR.nif";
  }


  const char* vrOptionsVertibirdAirframeOf(uint32_t model) {
    switch (model) {
      case 1:  return "Meshes\\XRocket\\FNVVR\\Airframe1.nif";
      case 2:  return "Meshes\\XRocket\\FNVVR\\Airframe2.nif";
      case 3:  return "Meshes\\XRocket\\FNVVR\\Airframe3.nif";
      case 4:  return "Meshes\\XRocket\\FNVVR\\Airframe4.nif";
      case 5:  return "Meshes\\XRocket\\FNVVR\\Airframe5.nif";
      case 6:  return "Meshes\\XRocket\\FNVVR\\Airframe5m.nif";
      case 7:  return "Meshes\\XRocket\\FNVVR\\Airframe5u.nif";
      case 8:  return "Meshes\\XRocket\\FNVVR\\AirframeGazelle.nif";
      case 9:  return "Meshes\\XRocket\\FNVVR\\AirframeAlouette.nif";
      case 10: return "Meshes\\XRocket\\FNVVR\\AirframeTrotter.nif";
      case 11: return "Meshes\\XRocket\\FNVVR\\AirframeShark.nif";
      case 12: return "Meshes\\XRocket\\FNVVR\\AirframeLittleBird.nif";   // 05/12: personal
      case 13: return "Meshes\\XRocket\\FNVVR\\AirframeApache.nif";
      case 14: return "Meshes\\XRocket\\FNVVR\\AirframeJatoVTOL.nif";   // 05/12: the personal jet
      default: return nullptr;
    }
  }


  const char* vrOptionsVertibirdCockpit() {
    // 09/11: the Falcão's hull is open at the front, closed by its own nose only: its paint's, whatever the cockpit option
    switch (g_options.vertibirdModel) {
      case 5:  return "Meshes\\XRocket\\FNVVR\\CabinFalcao.nif";
      case 6:  return "Meshes\\XRocket\\FNVVR\\CabinFalcao_mata.nif";
      case 7:  return "Meshes\\XRocket\\FNVVR\\CabinFalcao_urbana.nif";
      case 8:  return "Meshes\\XRocket\\FNVVR\\CabinGazelle.nif";
      case 9:  return "Meshes\\XRocket\\FNVVR\\CabinAlouette.nif";
      case 10: return "Meshes\\XRocket\\FNVVR\\CabinTrotter.nif";
      case 11: return "Meshes\\XRocket\\FNVVR\\CabinShark.nif";
      case 12: return "Meshes\\XRocket\\FNVVR\\CabinLittleBird.nif";   // 05/12: personal
      case 13: return "Meshes\\XRocket\\FNVVR\\CabinApache.nif";
      case 14: return "Meshes\\XRocket\\FNVVR\\CabinJatoVTOL.nif";   // 05/12: the personal jet
      default: break;
    }

    return g_options.vertibirdCockpit == 1 ? "Meshes\\XRocket\\FNVVR\\CabinPorts.nif" : "Meshes\\XRocket\\FNVVR\\CabinVR.nif";
  }


  const char* vrOptionsVertibirdAirframe() {
    switch (g_options.vertibirdModel) {
      case 1:  return "Meshes\\XRocket\\FNVVR\\Airframe1.nif";
      case 2:  return "Meshes\\XRocket\\FNVVR\\Airframe2.nif";
      case 3:  return "Meshes\\XRocket\\FNVVR\\Airframe3.nif";
      case 4:  return "Meshes\\XRocket\\FNVVR\\Airframe4.nif";
      case 5:  return "Meshes\\XRocket\\FNVVR\\Airframe5.nif";
      case 6:  return "Meshes\\XRocket\\FNVVR\\Airframe5m.nif";
      case 7:  return "Meshes\\XRocket\\FNVVR\\Airframe5u.nif";
      case 8:  return "Meshes\\XRocket\\FNVVR\\AirframeGazelle.nif";
      case 9:  return "Meshes\\XRocket\\FNVVR\\AirframeAlouette.nif";
      case 10: return "Meshes\\XRocket\\FNVVR\\AirframeTrotter.nif";
      case 11: return "Meshes\\XRocket\\FNVVR\\AirframeShark.nif";
      case 12: return "Meshes\\XRocket\\FNVVR\\AirframeLittleBird.nif";   // 05/12: personal
      case 13: return "Meshes\\XRocket\\FNVVR\\AirframeApache.nif";
      case 14: return "Meshes\\XRocket\\FNVVR\\AirframeJatoVTOL.nif";   // 05/12: the personal jet
      default: return nullptr;
    }
  }


  bool vrOptionsBloodOnScreen() {
    return g_options.bloodOnScreen;
  }


  bool vrOptionsModwvrBlood() {
    return g_options.modwvrBlood;
  }


  uint32_t vrOptionsBloodDrops() {
    return std::min(g_options.bloodDrops, 3u);
  }


  uint32_t vrOptionsWeaponSwap() {
    return std::min(g_options.weaponSwap, 2u);
  }


  bool vrOptionsGunBash() {
    return g_options.gunBash;
  }


  bool vrOptionsGunParry() {
    return g_options.gunParry;
  }


  uint32_t vrOptionsScopeSteady() {
    return std::min(g_options.scopeSteady, 3u);
  }


  uint32_t vrOptionsHeldSteady() {
    return std::min(g_options.heldSteady, 2u);
  }


  // 06/12 (the wrist flashlight, vr_flashlight.cpp): the menu's values
  namespace {
    constexpr float FlashlightPowers[5]  = { 0.7f, 1.0f, 1.3f, 1.6f, 2.0f };
    constexpr float FlashlightReaches[4] = { 10.0f, 15.0f, 25.0f, 35.0f };
    constexpr float FlashlightBeams[4]   = { 20.0f, 32.0f, 45.0f, 60.0f };
  }

  bool vrOptionsFlashlightOn() {
    return g_options.flashlight;
  }

  float vrOptionsFlashlightBrightness() {
    return FlashlightPowers[std::min(g_options.flashlightPower, 4u)];
  }

  float vrOptionsFlashlightRangeM() {
    return FlashlightReaches[std::min(g_options.flashlightReach, 3u)];
  }

  float vrOptionsFlashlightBeamDeg() {
    return FlashlightBeams[std::min(g_options.flashlightBeam, 3u)];
  }

  // 13/11 (co-op PvP): the user's own choice, given back after a torn left arm forced the Pip-Boy in front
  bool vrOptionsPipBoyInFront() {
    return g_options.pipBoyInFront;
  }


  uint32_t vrOptionsLieMode() {
    return std::min(g_options.lieMode, 2u);
  }


  float vrOptionsLieEyeHeight() {
    return 0.20f + 0.05f * float(std::min(g_options.lieEyeHeight, 14u));
  }


  float vrOptionsLieEyeAhead() {
    return -0.30f + 0.05f * float(std::min(g_options.lieEyeAhead, 12u));
  }


  float vrOptionsLieLegSpeed() {
    return 0.25f * float(std::min(g_options.lieLegSpeed, 3u) + 1u);
  }


  float vrOptionsLieLegSide() {
    return 0.25f * float(std::min(g_options.lieLegSide, 4u));
  }


  bool vrOptionsCoopVoice() {
    return g_options.coopVoice;
  }


  bool vrOptionsNetPose() {
    return g_options.netPose;
  }


  bool vrOptionsNetNpcPhysics() {
    return g_options.netNpcPhysics;
  }


  bool vrOptionsNetLetPull() {
    return g_options.netLetPull;
  }


  bool vrOptionsNetNameTags() {
    return g_options.netNameTags;
  }


  uint32_t vrOptionsVoiceGate() {
    return std::min(g_options.voiceGate, 2u);
  }


  namespace {
    uint32_t g_netBotMode = 0;
  }


  uint32_t vrOptionsNetBotMode() {
    return g_netBotMode;
  }


  // vr_weapon_hand.cpp: the BT orders (0 follow, 1 stay, 2 dismiss) and what is shown (0 follows, 1 stays, 2 dismissed,
  // 3 no BT of ours near, 4 piloted)
  void vrTitanOrder(uint32_t order);
  uint32_t vrTitanOrderState();
  // vr_weapon_hand.cpp (06/12): the player's bullets fly at their calibre's speed (d3d9.vrRealBullets)
  void vrSetRealBullets(bool on, const char* source);
  bool vrRealBulletsOn();
  // vr_gun_loose.cpp (07/12, armasolta0712): the firearm let go flies loose with physics (d3d9.vrLooseGun)
  void vrSetLooseGunOn(bool on, const char* by);
  bool vrLooseGunOn();
  // vr_trigger_hands.cpp (07/12 gatilho0712): d3d9.vrTriggerHysteresis / d3d9.vrHandSmoothing / d3d9.vrTwoHandFocus
  void vrSetTriggerHysteresis(bool on, const char* source);
  bool vrTriggerHysteresisOn();
  void vrSetHandSmoothing(bool on, const char* source);
  bool vrHandSmoothingOn();
  void vrSetTwoHandFocus(bool on, const char* source);
  bool vrTwoHandFocusOn();
  // vr_openxr_backend.cpp (07/12 perf0712c): d3d9.vrOpenXrInputNoWait
  void vrSetOpenXrInputNoWait(bool on, const char* by);
  bool vrOpenXrInputNoWait();
  void vrSetTracerWidth(float times, float minAngle, const char* source);
  float vrTracerWidth();
  void vrSetTracerLength(int32_t mode, const char* source);
  int32_t vrTracerLength();
  // vr_bullet_time_addon.cpp (06/12): the bullet time's mode (0 ours, 1 as the Native Bullet Time add-on) and button (0 stick, 1 B)
  void vrBulletTimeSetMode(uint32_t mode, const char* source);
  uint32_t vrBulletTimeMode();
  void vrBulletTimeSetButton(uint32_t button, const char* source);
  uint32_t vrBulletTimeButton();
  void vrBulletTimeWristSetRow(bool on, const char* source);
  bool vrBulletTimeWristRow();
  // vr_titan_wheel.cpp: the game's Companion Commands wheel on our BT (13/11)
  void vrTitanWheelRequest(const char* from);
  bool vrTitanWheelMenuRow();
  // vr_power_armor.cpp (18/11): get out of the game's power armour worn, left standing behind
  void vrPowerArmorRequestExit(const char* from);
  uint32_t vrPowerArmorMenuState();
  // 06/12 (vrPowerArmorWeight; vr_power_armor.h)
  void vrPowerArmorWeightMenu(int32_t noFall, int32_t impact, int32_t steps);
  bool vrPowerArmorNoFallDamageOn();
  bool vrPowerArmorImpactOn();
  bool vrPowerArmorStepRumbleOn();
  // 06/12 (vrPowerArmorDash; vr_power_armor.h)
  void vrPowerArmorDashMenu(int32_t on, uint32_t heightStep);
  bool vrPowerArmorDashOn();
  void vrPowerArmorDashSize(uint32_t sizeStep);   // 06/12 round 2
  // 06/12 (vr_pa_helmet.h)
  void vrPaHelmetMenu(int32_t on, int32_t glass, int32_t sizeStep, int32_t forwardStep, int32_t upStep, int32_t limits, int32_t inertia);
  uint32_t vrPaHelmetSetting(uint32_t which);
  void vrPaHelmetModelMenu(int32_t id);
  uint32_t vrPaHelmetModelChoices(uint32_t ids[8]);
  int32_t vrPaHelmetModelChosen();

  // vr_weapon_hand.cpp: the Pip-Boy editor (this session), the model worn back to its own place
  void vrSetPipBoyAdjustEdit(bool editing);
  bool vrPipBoyAdjustEdit();
  void vrPipBoyAdjustResetCurrent();
  // 12/11: the model worn held in the hand or worn on the wrist (0 as its Pip-Boy Selection Menu ini says, 1 wrist, 2 hand)
  uint32_t vrPipBoyTypeChoice();
  void vrSetPipBoyTypeChoice(uint32_t choice);
  // 12/11 tidy: the VR menu no longer lists the Pip-Boys carried (the Apparel "[ Trocar Pip-Boy ]" panel does); vrPipBoyChoices()
  // and vrChoosePipBoy() stay in vr_weapon_hand.cpp for that panel


  void vrVehicleMenuRequest(const char* from);   // vr_vehicle_menu.cpp

  // 06/12 (user's decisions 04:10; C:\src\fnv-re\menu-vr-enxugar.md): each row's place: the simple menu (0), the complete one only (1),
  // not in the menu at all (2: its value is still read from vr_options.ini / dxvk.conf as before). Decided by the row's tab and label here,
  // the rows themselves unchanged
  namespace {
    bool g_menuRebuild = false;
    bool g_menuDevRows = false;
    int  g_menuLoggedMode = -1;

    bool sameText(const char* a, const char* b) {
      return a && b && !std::strcmp(a, b);
    }

    uint8_t menuLevelOf(const char* tab, const char* label) {
      // A: removed (the image rows come back, in the complete menu, with d3d9.vrMenuDevRows)
      static const char* const ImageRows[] = {
        u8"Imagem: modo (ao reabrir)", u8"Imagem: qualidade do FSR 3.1 (ao reabrir)", u8"Upscaler externo (teste, ao reabrir)",
        u8"Upscaler externo: qualidade (ao reabrir)", u8"Upscaler externo: sa\u00EDda (ao reabrir)", u8"Nitidez do upscaler externo" };

      for (const char* row : ImageRows)
        if (sameText(label, row))
          return g_menuDevRows ? 1 : 2;

      if (sameText(tab, Fsr3TabImage))
        return g_menuDevRows ? 1 : 2;

      if (sameText(tab, "Testes") || sameText(label, u8"Backend (trocar: dxvk.conf + reiniciar)"))
        return 2;

      if (sameText(tab, "Armas") && sameText(label, u8"Troca de arma"))
        return 2;   // the one in Geral stays

      if (sameText(label, u8"Sombras de personagens") && vrGameShadowsOff())
        return 2;   // shown only when the game's shadows are on (when it can act)

      // D: to the complete menu (MODWVR's test rows)
      if (label && (!std::strncmp(label, u8"Jogo MODWVR:", 12) || sameText(label, u8"Lunetas MODWVR 1.2") || sameText(label, u8"Sangue estilo MODWVR")
       || sameText(label, ScopeTintText)))
        return 1;

      // B: the vehicles' fine tuning to the complete menu, but these
      if (sameText(tab, u8"Ve\u00EDculos") || sameText(tab, u8"Conforto no ve\u00EDculo")) {
        static const char* const Kept[] = {
          u8"Chamar ve\u00EDculo (menu)", u8"Vertibird: modelo", u8"Avi\u00E3o (P-51 Flight): modelo", u8"Warthog: modelo",
          u8"BT: Seguir", u8"BT: Ficar aqui", u8"BT: Dispensar",
          u8"Ritmo fixo", u8"1\u00AA pessoa: suavizar o giro", u8"3\u00AA pessoa: modo da c\u00E2mera", u8"1\u00AA pessoa: amortecer balan\u00E7o",
          u8"Desempenho no ve\u00EDculo" };

        for (const char* row : Kept)
          if (sameText(label, row))
            return 0;

        return 1;
      }

      // C and the rest: the simple menu
      return 0;
    }

    // 08/12 (menu0812; user: "nosso menu tá tudo bagunçado, cheio de funções misturadas, consegue melhorar?"): the tabs by theme.
    // The add() calls below keep the tab they always had (menuLevelOf above decides the simple / complete / removed level from it,
    // unchanged); here MenuTabs gives the tabs' order and MenuLayout the tab each row is shown in and its place there (its order in
    // the list, the most used first). A row not listed goes to the new tab of its add() tab (OldTabs, or the same name), after the
    // listed ones, in add() order (so the 55 rows of 'Armas no corpo' and the helicopter / jet / tank rows keep their order).
    // Only where a row is shown changes: each row still reads and writes the same option, and vr_options.ini is written and read
    // by key name (vrFormatOptions / vrParseOptions), never by the row's place. A new row: add() it, then list it here
    constexpr char TabGeneral[]  = u8"Geral";
    constexpr char TabImage[]    = u8"Imagem e FPS";
    constexpr char TabBody[]     = u8"Corpo";
    constexpr char TabMove[]     = u8"Movimento";
    constexpr char TabArmour[]   = u8"Armadura";
    constexpr char TabHolsters[] = u8"Coldres";
    constexpr char TabVisHolst[] = u8"Armas no corpo";
    constexpr char TabFirearms[] = u8"Armas de fogo";
    constexpr char TabMelee[]    = u8"Corpo a corpo";
    constexpr char TabSlowMo[]   = u8"Câmera lenta";
    constexpr char TabPipBoy[]   = u8"Pip-Boy";
    constexpr char TabSight[]    = u8"Visão e lanterna";
    constexpr char TabVehicles[] = u8"Veículos";
    constexpr char TabRide[]     = u8"Conforto no veículo";
    constexpr char TabOnline[]   = u8"Online";

    // At most 15 tabs: the classic look has 3 rows of 5 (vr_quick_menu.cpp TabsPerRow, RowTop); the terminal look 2 rows of any count
    const char* const MenuTabs[] = { TabGeneral, TabImage, TabBody, TabMove, TabArmour, TabHolsters, TabVisHolst, TabFirearms, TabMelee,
                                     TabSlowMo, TabPipBoy, TabSight, TabVehicles, TabRide, TabOnline };

    struct MenuTabMove { const char* from; const char* to; };
    const MenuTabMove OldTabs[] = {
      { u8"Lugares do corpo", TabHolsters }, { u8"Armas", TabFirearms }, { u8"Ajustes", TabFirearms }, { u8"Imagem", TabImage },
      { u8"Visual", TabImage } };

    struct MenuPlace { const char* label; const char* tab; };
    const MenuPlace MenuLayout[] = {
      // Geral: the menu itself, the weapon switch (18/11: on the first page, his request), the tongue
      { u8"Menu: simples / completo", TabGeneral },
      { u8"Troca de arma", TabGeneral },
      { "Idioma / Language", TabGeneral },
      { u8"Menus: travar eixo do analógico", TabGeneral },
      // Imagem e FPS: the image, then what costs FPS, then the effects
      { u8"Imagem: como o MODWVR (FSR 4)", TabImage },   // 08/12 (fsr4-0812)
      { u8"Imagem MODWVR: resolução (ao reabrir)", TabImage },
      { u8"Imagem MODWVR: qualidade (ao reabrir)", TabImage },
      { Fsr1AreaText, TabImage },
      { u8"Fov Render", TabImage },
      { u8"Frame Gen", TabImage },
      { u8"Virtual Desktop SSW: compatível", TabImage },
      { SharpenModeText, TabImage },
      { FsrSharpnessText, TabImage },
      { FsrContrastText, TabImage },
      { CasStrengthText, TabImage },
      { Fsr1AntiAliasText, TabImage },
      { ColourSaturationText, TabImage },
      { ColourCoolText, TabImage },
      { FogLevelText, TabImage },
      { u8"Desempenho no veículo", TabImage },
      { u8"Aeronaves: alcance dos objetos", TabImage },
      { u8"Controles: não esperar o VD", TabImage },
      { u8"Sombras de personagens", TabImage },
      { u8"Jogo MODWVR: sombras (certo ao reabrir)", TabImage },
      { u8"Jogo MODWVR: reflexo da água (certo ao reabrir)", TabImage },
      { u8"Jogo MODWVR: decalques 10 por quadro (certo ao reabrir)", TabImage },
      { u8"Jogo MODWVR: distâncias de LOD (mais longe; certo ao reabrir)", TabImage },
      { u8"Jogo MODWVR: carga 1 ms por quadro", TabImage },
      { "Sangue na tela", TabImage },
      { u8"Sangue estilo MODWVR", TabImage },
      { u8"Gotas de sangue", TabImage },
      // Corpo: the calibration and the body drawn
      { CalibrateText, TabBody },
      { WorldSizeText, TabBody },
      { u8"Jogar: sentado / em pé", TabBody },
      { ViewAboveText, TabBody },
      { BodyBehindText, TabBody },
      { ProfileText, TabBody },
      { u8"Rastreio por câmera", TabBody },
      { u8"Pescoço preso aos olhos", TabBody },
      { u8"Passos das pernas (MODWVR)", TabBody },
      { u8"Giro do tronco (MODWVR)", TabBody },
      // Movimento: turning, crouching, lying down
      { TurnText, TabMove },
      { SpeedText, TabMove },
      { SneakText, TabMove },
      { SeatedDepthText, TabMove },
      { u8"Deitar", TabMove },
      { u8"Deitado: altura da câmera", TabMove },
      { u8"Deitado: câmera p/ frente/trás", TabMove },
      { u8"Deitado: velocidade das pernas", TabMove },
      { u8"Deitado: pernas de lado ao andar", TabMove },
      // Armadura: the power armour and its helmet
      { u8"Armadura atômica", TabArmour },
      { u8"Capacete: tamanho", TabArmour },
      { u8"Capacete: vidro", TabArmour },
      { u8"Capacete: frente / trás", TabArmour },
      { u8"Capacete: limites do olhar", TabArmour },
      { u8"Capacete: interior", TabArmour },
      { u8"Capacete: modelo", TabArmour },
      { u8"Capacete: altura", TabArmour },
      { u8"Capacete: inércia", TabArmour },
      { u8"Armadura: sem dano de queda", TabArmour },
      { u8"Armadura: impacto no pouso", TabArmour },
      { u8"Armadura: vibração dos passos", TabArmour },
      // Coldres: the spheres, the eight holsters, the places on the body
      { u8"Esferas roxas", TabHolsters },
      { u8"Coldre 1", TabHolsters }, { u8"Coldre 2", TabHolsters }, { u8"Coldre 3", TabHolsters }, { u8"Coldre 4", TabHolsters },
      { u8"Coldre 5", TabHolsters }, { u8"Coldre 6", TabHolsters }, { u8"Coldre 7", TabHolsters }, { u8"Coldre 8", TabHolsters },
      { u8"Quadril esquerdo", TabHolsters },
      { u8"Quadril direito", TabHolsters },
      { u8"Pescoço (estimulante)", TabHolsters },
      { u8"Bolsa de munição", TabHolsters },
      { u8"Vibrar dentro do coldre", TabHolsters },
      // Armas no corpo: not listed (its own add() order)
      // Armas de fogo: reload, aim, the bullets, the magazines' editor
      { ReloadText, TabFirearms },
      { u8"Luneta: estabilizar a mira", TabFirearms },
      { u8"Estabilizar armas na mão", TabFirearms },
      { u8"Duas mãos: foco na mira", TabFirearms },
      { u8"Mãos: suavizar tremor", TabFirearms },
      { u8"Gatilho: histerese", TabFirearms },
      { AimAngleText, TabFirearms },
      { u8"Lunetas MODWVR 1.2", TabFirearms },
      { u8"Balas de verdade", TabFirearms },
      { u8"Rastro das balas: espessura", TabFirearms },
      { u8"Rastro das balas: comprimento", TabFirearms },
      { u8"Arma solta com física", TabFirearms },
      { u8"Barulho da arma ao sacudir", TabFirearms },
      { GripEditText, TabFirearms },
      // Corpo a corpo: melee, punches, the gun's butt and parry, the grip editors of melee weapons and NPCs
      { "Dano corpo a corpo", TabMelee },
      { MeleeTiltText, TabMelee },
      { u8"Coronhada", TabMelee },
      { u8"Defesa com a arma", TabMelee },
      { u8"NPCs lutam de frente", TabMelee },
      { u8"Soco: combo com finalizador", TabMelee },
      { u8"Finalizador derruba", TabMelee },
      { u8"Soco: só golpes para dentro", TabMelee },
      { u8"Pausa de impacto no golpe", TabMelee },
      { u8"Pausa de impacto: força", TabMelee },
      { u8"Vibração do golpe pela força", TabMelee },
      { u8"Soco: som de impacto forte", TabMelee },
      { u8"Soco: efeito no impacto", TabMelee },
      { MeleeEditText, TabMelee },
      { HoldEditText, TabMelee },
      // Câmera lenta: the slow motion, the wrist's, the last shot's camera
      { u8"Câmera lenta: modo", TabSlowMo },
      { u8"Câmera lenta: botão", TabSlowMo },
      { u8"Câmera lenta no pulso", TabSlowMo },
      { u8"Câmera do último tiro", TabSlowMo },
      // Pip-Boy
      { PipBoyFrontText, TabPipBoy },
      { PipBoySizeText, TabPipBoy },
      { u8"Abrir o Pip-Boy", TabPipBoy },
      { u8"Controles do Pip-Boy aberto", TabPipBoy },
      { LivePipBoyText, TabPipBoy },
      { u8"Tela fechada", TabPipBoy },
      { u8"Pip-Boy sempre ligado (teste)", TabPipBoy },
      { u8"Este Pip-Boy fica", TabPipBoy },
      { u8"Ajustar posição do Pip-Boy", TabPipBoy },
      { u8"Posição do Pip-Boy: padrão deste modelo", TabPipBoy },
      // Visão e lanterna: the night vision (on its own, in the scope, in the binoculars), the scope's colour, the wrist lamp
      { NightVisionText, TabSight },
      { NightVisionModeText, TabSight },
      { ScopeMarkText, TabSight },
      { BinocularMarkText, TabSight },
      { ScopeTintText, TabSight },
      { u8"Lanterna no pulso", TabSight },
      { u8"Lanterna: brilho", TabSight },
      { u8"Lanterna: alcance", TabSight },
      { u8"Lanterna: abertura", TabSight },
      // Veículos: call one, the models, BT's orders, then each vehicle's own rows (helicopters, jet, tanks: add() order)
      { u8"Chamar veículo (menu)", TabVehicles },
      { u8"Vertibird: modelo", TabVehicles },
      { u8"Avião (P-51 Flight): modelo", TabVehicles },
      { u8"Warthog: modelo", TabVehicles },
      { u8"BT: Seguir", TabVehicles },
      { u8"BT: Ficar aqui", TabVehicles },
      { u8"BT: Dispensar", TabVehicles },
      { u8"BT: Comandos (roda)", TabVehicles },
      { u8"Paraquedas: visão", TabVehicles },
      { u8"Motos do Drivables: ajuda na curva", TabVehicles },
      { "Cabine do Vertibird", TabVehicles },
      { u8"Vertibird: cockpit", TabVehicles },
      { "Vertibird: voo livre (loop e giro)", TabVehicles },
      // Conforto no veículo: the vehicle cameras
      { u8"3ª pessoa: modo da câmera", TabRide },
      { u8"1ª pessoa: suavizar o giro", TabRide },
      { u8"Ritmo fixo", TabRide },
      { u8"1ª pessoa: amortecer balanço", TabRide },
      { u8"1ª pessoa: escurecer ao girar", TabRide },
      { u8"3ª pessoa: suavizar o giro", TabRide },
      { u8"3ª pessoa: escurecer ao girar", TabRide },
      { u8"3ª pessoa: câmera preguiçosa", TabRide },
      { u8"3ª pessoa: folga da câmera", TabRide },
      { u8"Passos: ângulo", TabRide },
      { u8"Passos: piscar", TabRide },
      { u8"Horizonte nivelado: carros e motos", TabRide },
      // Online
      { u8"Tela de salas", TabOnline },
      { u8"PvP", TabOnline },
      { u8"Sala: jogadores e controles", TabOnline },
      { u8"Dar item", TabOnline },
      { u8"Chat de texto", TabOnline },
      { u8"Voz no co-op", TabOnline },
      { u8"Microfone: sensibilidade", TabOnline },
      { u8"Nome em cima do outro", TabOnline },
      { u8"Amigo pode me puxar", TabOnline } };

    constexpr uint32_t NotListed = 100000;

    struct MenuPlaceOf {
      const char* tab;     // the tab shown (raw text, before page())
      uint32_t    rank;    // its place in MenuLayout, NotListed if by its add() tab
    };

    // The same text whatever its spelling in the source (UTF-8 or the code page)
    MenuPlaceOf menuPlaceOf(const char* tab, const char* label) {
      static const std::map<std::string, uint32_t> byLabel = [] {
        std::map<std::string, uint32_t> m;

        for (uint32_t i = 0; i < uint32_t(std::size(MenuLayout)); i++)
          m.emplace(codePage(MenuLayout[i].label), i);

        return m;
      }();

      auto found = label ? byLabel.find(codePage(label)) : byLabel.end();

      if (found != byLabel.end())
        return { MenuLayout[found->second].tab, found->second };

      for (const MenuTabMove& move : OldTabs)
        if (sameText(tab, move.from))
          return { move.to, NotListed };

      return { tab, NotListed };
    }

    // The tab's place in MenuTabs; a tab not there after them, in the order first met
    uint32_t menuTabRank(const char* tab, std::vector<std::string>& others) {
      std::string text = codePage(tab);

      for (uint32_t i = 0; i < uint32_t(std::size(MenuTabs)); i++)
        if (codePage(MenuTabs[i]) == text)
          return i;

      auto at = std::find(others.begin(), others.end(), text);

      if (at == others.end()) {
        others.push_back(text);
        at = others.end() - 1;
      }

      return 100 + uint32_t(at - others.begin());
    }
  }


  bool vrOptionsMenuRebuildWanted() {
    bool wanted = g_menuRebuild;
    g_menuRebuild = false;
    return wanted;
  }


  void vrSetMenuDevRows(bool on) {
    g_menuDevRows = on;
  }


  std::vector<VrMenuItem> vrOptionsMenuItems() {
    std::vector<VrMenuItem> items;
    // 08/12 (menu0812): each row's place (tab rank, place in it, add() order), the rows sorted by it before the level filter below
    struct Order { uint32_t tab, rank, index; };
    std::vector<Order> order;
    std::vector<std::string> otherTabs;
    uint32_t placedByLabel = 0;
    std::string placedByTab;
    auto add = [&] (const char* tab, const char* label, std::vector<std::string> values,
        std::function<uint32_t()> get, std::function<void(uint32_t)> set) {
      MenuPlaceOf place = menuPlaceOf(tab, label);   // 08/12 (the tabs by theme); the level still from the add() tab
      items.push_back({ page(place.tab), page(label), std::move(values), std::move(get),
        [set] (uint32_t v) { set(v); notifyChanged(); } });
      items.back().level = menuLevelOf(tab, label);   // 06/12 (the menu slimmed)
      order.push_back({ menuTabRank(place.tab, otherTabs), place.rank, uint32_t(order.size()) });

      if (place.rank != NotListed)
        placedByLabel++;
      else if (items.back().level < 2 && !sameText(place.tab, TabVisHolst) && !sameText(place.tab, TabVehicles))
        placedByTab += str::format(placedByTab.empty() ? "" : ", ", "'", label, "'");
    };

    // 09/11 (user: "the menu separated, everything organized"): each thing where one looks for it. Each tab has at most 9 rows (vr_quick_menu.cpp)

    // 06/12 (the menu slimmed): the simple or the complete menu, always first; switching builds the open menu again
    add(u8"Geral", u8"Menu: simples / completo", { page(u8"Simples"), page(u8"Completo") },
      [] { return g_options.menuFull ? 1u : 0u; }, [] (uint32_t v) { g_options.menuFull = v != 0; g_menuRebuild = true; });

    // Geral: who plays, in which tongue (06/11: the first thing on the first page, in both tongues)
    add(u8"Geral", "Idioma / Language", { codePage(u8"Português"), "English" },
      [] { return vrMenuEnglish() ? 1u : 0u; }, [] (uint32_t v) { g_options.language = v; });
    add(u8"Geral", ProfileText, names(ProfileNames, VrProfileCount),
      [] { return std::min(g_options.profile, VrProfileCount - 1); }, [] (uint32_t v) { g_options.profile = v; });
    add(u8"Geral", CalibrateText, { page(CalibrateGoText), page(CalibrateGoText) },
      [] { return 0u; }, [] (uint32_t) { vrRequestCalibration(); });
    // 18/11 (user: "the holsters / wheel choice does not appear offline"): the same row as Armas' first one, here too where the first page is looked at
    add(u8"Geral", u8"Troca de arma", { page(u8"Coldres"), page(u8"Roleta"), page(u8"Os dois") },
      [] { return std::min(g_options.weaponSwap, 2u); }, [] (uint32_t v) { g_options.weaponSwap = std::min(v, 2u); });

    // Movimento
    add("Movimento", TurnText, { page(TurnSnapText), page(TurnSmoothText) },
      [] { return g_options.smoothTurn ? 1u : 0u; }, [] (uint32_t v) { g_options.smoothTurn = v != 0; });
    {
      std::vector<std::string> speeds;
      for (uint32_t i = 0; i < VrSmoothTurnSpeedSteps; i++)
        speeds.push_back(std::to_string(int(vrSmoothTurnStepToSpeed(i))) + "\xB0/s");
      add("Movimento", SpeedText, speeds, [] { return vrSmoothTurnSpeedToStep(g_options.smoothTurnSpeed); },
        [] (uint32_t v) { g_options.smoothTurnSpeed = vrSmoothTurnStepToSpeed(v); });
    }
    add("Movimento", SneakText, { page(SneakButtonText), page(SneakCrouchText), page(SneakSeatedText) },
      [] { return g_options.seated ? 2u : g_options.physicalSneak ? 1u : 0u; },
      [] (uint32_t v) { g_options.physicalSneak = v == 1; g_options.seated = v == 2; });
    // 10/11 (user: "an option in the VR menu: lie down for real, or the right stick: one push crouches, the second lies")
    add("Movimento", u8"Deitar", { page(u8"Analógico (1º agacha, 2º deita)"), page(u8"De verdade (corpo rastreado)"), page(u8"Os dois") },
      [] { return std::min(g_options.lieMode, 2u); }, [] (uint32_t v) { g_options.lieMode = std::min(v, 2u); });
    add("Movimento", SeatedDepthText, names(SeatedDepthNames, VrSeatedDepthSteps),
      [] { return std::min(g_options.seatedDepth, VrSeatedDepthSteps - 1); }, [] (uint32_t v) { g_options.seatedDepth = v; });
    // 07/12 (perf0712c; user: "pode fazer a opção dos controles"; d3d9.vrOpenXrInputNoWait): the controls read without waiting for VD's
    // xrEndFrame (the 20-30 ms hitches), those frames with the buttons one frame old; saved (InputNoWait=)
    add("Movimento", u8"Controles: não esperar o VD", offOn(), [] { return vrOpenXrInputNoWait() ? 1u : 0u; },
      [] (uint32_t v) { vrSetOpenXrInputNoWait(v != 0, "the VR menu"); g_options.inputNoWait = v ? 1 : 0; });

    // Corpo
    add("Corpo", WorldSizeText, names(WorldSizeNames, VrWorldSizeSteps),
      [] { return std::min(profile().worldSize, VrWorldSizeSteps - 1); }, [] (uint32_t v) { profile().worldSize = v; });
    // 01/12 (the neck's hole on steps: the body's head held under the eyes on foot; d3d9.vrBodyNeckLock, this row for the session)
    add("Corpo", u8"Pescoço preso aos olhos", offOn(), [] { return vrBodyNeckLock() ? 1u : 0u; },
      [] (uint32_t v) { vrSetBodyNeckLock(v != 0, "the VR menu"); g_options.neckLock = v ? 1 : 0; });   // 06/12: saved (NeckLock=)
    // 01/12 (MODWVR 1.2 stage 2: the pelvis and legs behind the torso, planted feet and steps; d3d9.vrBodyLegSteps, this row for the session)
    add("Corpo", u8"Passos das pernas (MODWVR)", offOn(), [] { return vrBodyLegSteps() ? 1u : 0u; },
      [] (uint32_t v) { vrSetBodyLegSteps(v != 0, "the VR menu"); g_options.legSteps = v ? 1 : 0; });   // 06/12: saved (LegSteps=)
    // 01/12 (MODWVR 1.2's full body: the torso turns late, the head alone; d3d9.vrBodyTurnModwvr, this row for the session)
    add("Corpo", u8"Giro do tronco (MODWVR)", offOn(), [] { return vrBodyTurnModwvr() ? 1u : 0u; },
      [] (uint32_t v) { vrSetBodyTurnModwvr(v != 0, "the VR menu"); g_options.bodyTurn = v ? 1 : 0; });   // 06/12: saved (BodyTurnModwvr=)
    // 01/12 (MODWVR 1.2 "Camera Tracking"): Ligado = the headset's body tracking (as before); Desligado = the body from the headset and the controllers
    add("Corpo", u8"Rastreio por câmera", offOn(), [] { return vrBodyCameraTracking() ? 1u : 0u; },
      [] (uint32_t v) { vrSetBodyCameraTracking(v != 0, "the VR menu"); g_options.cameraTracking = v ? 1 : 0; });   // 06/12: saved (CameraTracking=)
    add("Corpo", BodyBehindText, names(BodyBehindNames, VrBodyBehindSteps),
      [] { return std::min(g_options.bodyBehind, VrBodyBehindSteps - 1); }, [] (uint32_t v) { g_options.bodyBehind = v; });
    items.back().noWrap = true;
    // 18/11 (user: "raise my view"): the eyes this much higher over the drawn body (the body lowered under the camera; the real eye height, the floor and the calibration are untouched)
    // 06/12 (user, seated: standing up raised the character): automatic (the head says seated or standing), seated (as before), standing; saved
    add("Corpo", u8"Jogar: sentado / em pé", { page(u8"Automático"), page(u8"Sentado"), page(u8"Em pé") },
      [] { return std::min(vrSeatedStandMode(), 2u); },
      [] (uint32_t v) { g_options.seatedStand = std::min(v, 2u); vrSeatedStandSetMode(g_options.seatedStand, "the VR menu"); });
    add("Corpo", ViewAboveText, names(ViewAboveNames, VrViewAboveSteps),
      [] { return std::min(g_options.viewAbove, VrViewAboveSteps - 1); }, [] (uint32_t v) { g_options.viewAbove = v; });
    // 29/11 (log ff40-corpo 6907-6911 and 7810-7815: '-10 cm' then '<' gave '40 cm', the body 0.3-0.7 m down and bent 13-25 degrees)
    items.back().noWrap = true;
    // 18/11 (user: Fallout 4's power armor in New Vegas, stage 2): get out of the power armour worn; it stays standing behind, both grips
    // at its chest get in again (vr_power_armor.cpp; off with d3d9.vrPowerArmorEnter False)
    add("Corpo", u8"Armadura atômica", { page(u8"Sair (fica em pé atrás)"), page(u8"Nenhuma vestida"), page(u8"Saindo..."), page(u8"Desligada") },
      [] { return std::min(vrPowerArmorMenuState(), 3u); }, [] (uint32_t) { vrPowerArmorRequestExit("the VR menu's Corpo tab"); });
    // 06/12 (user: "Titans of The New West, remember the suit that opens?"; its ideas in our code, vrPowerArmorWeight): only while one is worn;
    // saved in vr_options.ini (PowerArmorNoFall / PowerArmorImpact / PowerArmorSteps), the d3d9.vrPowerArmor* keys until chosen here
    add("Corpo", u8"Armadura: sem dano de queda", offOn(), [] { return vrPowerArmorNoFallDamageOn() ? 1u : 0u; },
      [] (uint32_t v) { g_options.paNoFall = v != 0 ? 1 : 0; vrPowerArmorWeightMenu(g_options.paNoFall, g_options.paImpact, g_options.paSteps); });
    add("Corpo", u8"Armadura: impacto no pouso", offOn(), [] { return vrPowerArmorImpactOn() ? 1u : 0u; },
      [] (uint32_t v) { g_options.paImpact = v != 0 ? 1 : 0; vrPowerArmorWeightMenu(g_options.paNoFall, g_options.paImpact, g_options.paSteps); });
    add("Corpo", u8"Armadura: vibração dos passos", offOn(), [] { return vrPowerArmorStepRumbleOn() ? 1u : 0u; },
      [] (uint32_t v) { g_options.paSteps = v != 0 ? 1 : 0; vrPowerArmorWeightMenu(g_options.paNoFall, g_options.paImpact, g_options.paSteps); });
    // 06/12 (user: "the original mod", the power-armour helmet add-on of his pictures): the helmet's inside (vr_pa_helmet.cpp) in place of our
    // dashboard's rows (that dashboard stays in the code, off: d3d9.vrPowerArmorDash). Saved in vr_options.ini (PaHelmet*)
    add("Corpo", u8"Capacete: interior", offOn(), [] { return vrPaHelmetSetting(0); },
      [] (uint32_t v) { g_options.paHelmet[0] = int32_t(v); vrPaHelmetMenu(g_options.paHelmet[0], g_options.paHelmet[1], g_options.paHelmet[2],
        g_options.paHelmet[3], g_options.paHelmet[4], g_options.paHelmet[5], g_options.paHelmet[6]); });
    add("Corpo", u8"Capacete: vidro", offOn(), [] { return vrPaHelmetSetting(1); },
      [] (uint32_t v) { g_options.paHelmet[1] = int32_t(v); vrPaHelmetMenu(g_options.paHelmet[0], g_options.paHelmet[1], g_options.paHelmet[2],
        g_options.paHelmet[3], g_options.paHelmet[4], g_options.paHelmet[5], g_options.paHelmet[6]); });
    add("Corpo", u8"Capacete: tamanho", { "1,6", "1,8", "2,0", "2,2", "2,4" }, [] { return vrPaHelmetSetting(2); },
      [] (uint32_t v) { g_options.paHelmet[2] = int32_t(v); vrPaHelmetMenu(g_options.paHelmet[0], g_options.paHelmet[1], g_options.paHelmet[2],
        g_options.paHelmet[3], g_options.paHelmet[4], g_options.paHelmet[5], g_options.paHelmet[6]); });
    items.back().noWrap = true;
    add("Corpo", u8"Capacete: frente / trás", { "-6 cm", "-3 cm", "0", "+3 cm", "+6 cm" }, [] { return vrPaHelmetSetting(3); },
      [] (uint32_t v) { g_options.paHelmet[3] = int32_t(v); vrPaHelmetMenu(g_options.paHelmet[0], g_options.paHelmet[1], g_options.paHelmet[2],
        g_options.paHelmet[3], g_options.paHelmet[4], g_options.paHelmet[5], g_options.paHelmet[6]); });
    items.back().noWrap = true;
    add("Corpo", u8"Capacete: altura", { "-4 cm", "-2 cm", "0", "+2 cm", "+4 cm" }, [] { return vrPaHelmetSetting(4); },
      [] (uint32_t v) { g_options.paHelmet[4] = int32_t(v); vrPaHelmetMenu(g_options.paHelmet[0], g_options.paHelmet[1], g_options.paHelmet[2],
        g_options.paHelmet[3], g_options.paHelmet[4], g_options.paHelmet[5], g_options.paHelmet[6]); });
    items.back().noWrap = true;
    add("Corpo", u8"Capacete: limites do olhar", offOn(), [] { return vrPaHelmetSetting(5); },
      [] (uint32_t v) { g_options.paHelmet[5] = int32_t(v); vrPaHelmetMenu(g_options.paHelmet[0], g_options.paHelmet[1], g_options.paHelmet[2],
        g_options.paHelmet[3], g_options.paHelmet[4], g_options.paHelmet[5], g_options.paHelmet[6]); });
    add("Corpo", u8"Capacete: inércia", offOn(), [] { return vrPaHelmetSetting(6); },
      [] (uint32_t v) { g_options.paHelmet[6] = int32_t(v); vrPaHelmetMenu(g_options.paHelmet[0], g_options.paHelmet[1], g_options.paHelmet[2],
        g_options.paHelmet[3], g_options.paHelmet[4], g_options.paHelmet[5], g_options.paHelmet[6]); });
    // 06/12 (user: "it seems to have more models, only one showed"): the interior's model, only those whose file is there; live
    {
      static const char* const ModelLabels[8] = { u8"Automático (pelo capacete)", u8"T-51b", u8"T-45d", u8"Enclave", u8"Enclave (limpo)", u8"T-60", u8"Raider", u8"Overboss" };
      static uint32_t modelIds[8] = { };
      static uint32_t modelCount = 0;
      modelCount = vrPaHelmetModelChoices(modelIds);
      std::vector<std::string> models;

      for (uint32_t i = 0; i < modelCount; i++)
        models.push_back(page(ModelLabels[modelIds[i]]));

      add("Corpo", u8"Capacete: modelo", models, [] {
          int32_t chosen = vrPaHelmetModelChosen();

          for (uint32_t i = 0; i < modelCount; i++) {
            if (int32_t(modelIds[i]) == chosen)
              return i;
          }

          return 0u;
        }, [] (uint32_t v) { g_options.paHelmetModel = int32_t(modelIds[std::min(v, modelCount ? modelCount - 1 : 0u)]); vrPaHelmetModelMenu(g_options.paHelmetModel); });
    }

    // 14/11 (user: "I can't delete / turn off the spheres I don't want to use"): Coldres = the spheres' mode and the eight numbered holsters
    // (MODWVR 1.1.5's, on / off; a holster off has no ball, no zone, no pull; saved in holsters8.ini); Lugares do corpo = the places that
    // were already there (hips, neck, ammo pouch; saved in body_slots.ini). Each tab has at most 9 rows
    add(u8"Coldres", u8"Esferas roxas", { page(u8"Só ao mexer"), page(u8"Sempre"), page(u8"Nunca") },
      [] { return std::min(vrHolsters8BallMode(), 2u); }, [] (uint32_t v) { vrSetHolsters8BallMode(v); });

    {
      static const char* const HolsterNames[VrHolsterCount] = { u8"Coldre 1", u8"Coldre 2", u8"Coldre 3", u8"Coldre 4", u8"Coldre 5", u8"Coldre 6", u8"Coldre 7", u8"Coldre 8" };

      for (uint32_t i = 0; i < VrHolsterCount; i++)
        add(u8"Coldres", HolsterNames[i], offOn(), [i] { return vrHolsters8On(i) ? 1u : 0u; }, [i] (uint32_t v) { vrSetHolsters8On(i, v != 0); });
    }

    add(u8"Lugares do corpo", u8"Quadril esquerdo", offOn(), [] { return vrBodySlotOn(VrBodySlot::LeftHip) ? 1u : 0u; },
      [] (uint32_t v) { vrSetBodySlotOn(VrBodySlot::LeftHip, v != 0); });
    add(u8"Lugares do corpo", u8"Quadril direito", offOn(), [] { return vrBodySlotOn(VrBodySlot::RightHip) ? 1u : 0u; },
      [] (uint32_t v) { vrSetBodySlotOn(VrBodySlot::RightHip, v != 0); });
    add(u8"Lugares do corpo", u8"Pescoço (estimulante)", offOn(), [] { return vrBodySlotOn(VrBodySlot::Neck) ? 1u : 0u; },
      [] (uint32_t v) { vrSetBodySlotOn(VrBodySlot::Neck, v != 0); });
    add(u8"Lugares do corpo", u8"Bolsa de munição", offOn(), [] { return vrBodySlotOn(VrBodySlot::Pouch) ? 1u : 0u; },
      [] (uint32_t v) { vrSetBodySlotOn(VrBodySlot::Pouch, v != 0); });
    // 01/12 (MODWVR 1.2): the hand inside a holster / the backpack zone buzzes (d3d9.vrHolsterInsideHaptic; this row for the session)
    add(u8"Lugares do corpo", u8"Vibrar dentro do coldre", offOn(), [] { return vrHolsterInsideHaptic() ? 1u : 0u; },
      [] (uint32_t v) { vrSetHolsterInsideHapticOn(v != 0); g_options.holsterHaptic = v ? 1 : 0; });   // 06/12: saved (HolsterHaptic=)

    // 07/12 (user: the add-on Visible Holsters v1.0.3 written again in FNVVR, its MCM pages as these rows; vr_vis_holsters.cpp): the weapons kept on the
    // body shown where they are kept. Saved in fnvvr\vr_visholsters_saved.ini [Settings] (wins over dxvk.conf's d3d9.vrVisHolster*). The simple menu has
    // the first rows; the fine tuning (each kind's hang, the pauses, power armour) is in the complete menu
    {
      static const char* const VisTab = u8"Armas no corpo";
      auto visSteps = [] (float lo, float hi, float step, int decimals, const char* suffix) {
        std::vector<std::string> values;
        int n = int(std::floor((hi - lo) / step + 0.5f));

        for (int i = 0; i <= n; i++) {
          char text[48];
          float v = lo + step * float(i);

          if (std::fabs(v) < 0.5f * step)
            v = 0.0f;

          std::snprintf(text, sizeof(text), "%.*f%s", decimals, v, suffix);
          std::string value = text;
          std::replace(value.begin(), value.end(), '.', ',');
          values.push_back(value);
        }

        return values;
      };
      auto visRow = [&] (const char* label, uint32_t id, float lo, float hi, float step, int decimals, const char* suffix, uint8_t level) {
        std::vector<std::string> values = visSteps(lo, hi, step, decimals, suffix);
        int count = int(values.size());
        add(VisTab, label, std::move(values),
          [id, lo, step, count] {
            int i = int(std::floor((vrVisHolsterGet(id) - lo) / step + 0.5f));
            return uint32_t(std::clamp(i, 0, count - 1));
          },
          [id, lo, step] (uint32_t v) { vrVisHolsterSet(id, lo + step * float(v)); });
        items.back().noWrap = true;
        items.back().level = std::max(items.back().level, level);
      };
      auto visOnOff = [&] (const char* label, uint32_t id, uint8_t level) {
        add(VisTab, label, offOn(), [id] { return vrVisHolsterGet(id) >= 0.5f ? 1u : 0u; }, [id] (uint32_t v) { vrVisHolsterSet(id, v ? 1.0f : 0.0f); });
        items.back().level = std::max(items.back().level, level);
      };
      auto visChoice = [&] (const char* label, uint32_t id, std::vector<std::string> values, uint8_t level) {
        uint32_t last = uint32_t(values.size()) - 1;
        add(VisTab, label, std::move(values), [id, last] { return std::min(uint32_t(std::max(vrVisHolsterGet(id), 0.0f) + 0.5f), last); },
          [id] (uint32_t v) { vrVisHolsterSet(id, float(v)); });
        items.back().level = std::max(items.back().level, level);
      };

      // The simple menu
      visOnOff(u8"Mostrar armas no corpo", VisEnabled, 0);
      visOnOff(u8"Armas nos coldres numerados", VisShowNumbered, 0);
      visChoice(u8"Arma guardada sem coldre", VisPutAwayAt, { page(u8"Não mostrar"), page(u8"Nas costas"), page(u8"Quadril antigo") }, 0);
      visChoice(u8"Lado da arma guardada", VisSide, { page(u8"Mão que segurava"), page(u8"Sempre esquerda"), page(u8"Sempre direita") }, 0);
      visOnOff(u8"Sacar pela empunhadura", VisGripToDraw, 0);
      visOnOff(u8"Ombros guardam uma arma", VisShoulders, 0);
      visOnOff(u8"Segunda mão pega do ombro", VisTwoWeapons, 0);
      visRow(u8"Tamanho das armas", VisScale, 0.5f, 2.0f, 0.05f, 2, "", 0);
      // 07/12: the selfie view (a copy of the body in front of you, called by a hand held over the head)
      visOnOff(u8"Selfie (mão acima da cabeça)", VisSelfie, 0);

      // The complete menu
      visRow(u8"Empunhadura: distância", VisGripRadius, 2.0f, 60.0f, 1.0f, 0, " un.", 1);
      visRow(u8"Ombro: distância para pegar", VisGrabRadius, 4.0f, 60.0f, 1.0f, 0, " un.", 1);
      visOnOff(u8"Arma no lugar da bolinha", VisReplaceBalls, 1);
      visOnOff(u8"Girar a mão define o ângulo", VisSetAngle, 1);
      add(VisTab, u8"Voltar todos os ângulos", { page(u8"Voltar"), page(u8"Voltar") }, [] { return 0u; },
        [] (uint32_t) { vrVisHolstersResetAngles("the VR menu"); });
      items.back().level = 1;
      visOnOff(u8"Esconder em menus", VisHideInMenus, 1);
      visRow(u8"Pausa ao trocar de coldre", VisSwapPause, 0.0f, 3.0f, 0.1f, 1, " s", 1);
      visRow(u8"Pausa ao equipar", VisNewPause, 0.0f, 5.0f, 0.1f, 1, " s", 1);
      visRow(u8"Armadura: armas mais para fora", VisPaOutward, -0.2f, 0.3f, 0.01f, 2, " m", 1);
      visRow(u8"Armadura: costas mais para trás", VisPaBehind, -0.2f, 0.3f, 0.01f, 2, " m", 1);

      static const char* const KindLabels[VisHangKinds][VisHangValues] = {
        { u8"Pistolas: inclinar p/ frente", u8"Pistolas: girar p/ fora", u8"Pistolas: torcer no cano",
          u8"Pistolas: mover p/ frente", u8"Pistolas: mover p/ fora", u8"Pistolas: mover p/ cima" },
        { u8"Fuzis: inclinar p/ frente", u8"Fuzis: girar p/ fora", u8"Fuzis: torcer no cano",
          u8"Fuzis: mover p/ frente", u8"Fuzis: mover p/ fora", u8"Fuzis: mover p/ cima" },
        { u8"Corpo a corpo: inclinar p/ frente", u8"Corpo a corpo: girar p/ fora", u8"Corpo a corpo: torcer no cano",
          u8"Corpo a corpo: mover p/ frente", u8"Corpo a corpo: mover p/ fora", u8"Corpo a corpo: mover p/ cima" },
        { u8"Arremesso: inclinar p/ frente", u8"Arremesso: girar p/ fora", u8"Arremesso: torcer no cano",
          u8"Arremesso: mover p/ frente", u8"Arremesso: mover p/ fora", u8"Arremesso: mover p/ cima" },
        { u8"Costas: inclinar de lado", u8"Costas: girar no comprimento", u8"Costas: torcer no cano",
          u8"Costas: mover p/ frente", u8"Costas: mover p/ fora", u8"Costas: mover p/ cima" },
      };

      for (uint32_t kind = 0; kind < VisHangKinds; kind++) {
        for (uint32_t v = 0; v < 3; v++)
          visRow(KindLabels[kind][v], vrVisHang(kind, v), -180.0f, 180.0f, 5.0f, 0, "\xB0", 1);

        for (uint32_t v = 3; v < 6; v++)
          visRow(KindLabels[kind][v], vrVisHang(kind, v), -0.5f, 0.5f, 0.01f, 2, " m", 1);
      }

      visRow(u8"Costas: duas armas em V", VisBothLean, -45.0f, 45.0f, 1.0f, 0, "\xB0", 1);
      visRow(u8"Costas: duas armas, afastar", VisBothApart, -0.3f, 0.3f, 0.01f, 2, " m", 1);
      visRow(u8"Selfie: distância", VisSelfieDistance, 30.0f, 1000.0f, 5.0f, 0, " un.", 1);
      visRow(u8"Selfie: altura da mão", VisSelfieRaise, -50.0f, 100.0f, 1.0f, 0, " un.", 1);
      visRow(u8"Selfie: tempo segurando", VisSelfieHold, 0.0f, 5.0f, 0.1f, 1, " s", 1);
      visOnOff(u8"Armas no corpo: log detalhado", VisTrace, 1);
    }

    // Armas
    // 17/11 (user: "why doesn't the wheel on right grip + trigger work? an option: the holsters or the wheel"): Coldres = the holsters only (the grip
    // + trigger does nothing); Roleta = the wheel only (no holsters: the weapon follows the game and the right grip is free for the wheel);
    // Os dois = today's (the wheel opens only with the right hand empty: with a weapon out the right grip is the weapon's)
    add("Armas", u8"Troca de arma", { page(u8"Coldres"), page(u8"Roleta"), page(u8"Os dois") },
      [] { return std::min(g_options.weaponSwap, 2u); }, [] (uint32_t v) { g_options.weaponSwap = std::min(v, 2u); });
    // 17/11 (user: "coronhada" and "defesa"): the gun swung fast hits what it strikes (a pistol's or a rifle's butt and side, with the game's blow, sound and stagger,
    // 0.8 s apart); held across a melee swing it parries it
    add("Armas", u8"Coronhada", offOn(), [] { return g_options.gunBash ? 1u : 0u; }, [] (uint32_t v) { g_options.gunBash = v != 0; });
    add("Armas", u8"Defesa com a arma", offOn(), [] { return g_options.gunParry ? 1u : 0u; }, [] (uint32_t v) { g_options.gunParry = v != 0; });
    // 06/12 (user: "as armas que tem mira: quando eu tiver mirando elas nao ficarem tremendo muito"): the One-Euro filter's strength while sighting
    add("Armas", u8"Luneta: estabilizar a mira", { page(u8"Desligado"), page(u8"Leve"), page(u8"M\u00E9dia"), page(u8"Forte") },
      [] { return std::min(g_options.scopeSteady, 3u); }, [] (uint32_t v) { g_options.scopeSteady = std::min(v, 3u); });
    // 06/12 (user: "many weapons tremble a lot"): both hands on a gun, not sighting: a light filter on its turn (vr_weapon_hand.cpp, g_heldSteadyOn)
    add("Armas", u8"Estabilizar armas na m\u00E3o", { page(u8"Desligado"), page(u8"Leve"), page(u8"M\u00E9dia") },
      [] { return std::min(g_options.heldSteady, 2u); }, [] (uint32_t v) { g_options.heldSteady = std::min(v, 2u); });
    // 07/12 (gatilho0712, vr_trigger_hands.cpp; cyberpunk-vr-port, MIT): saved (TriggerHysteresis=, HandSmoothing=, TwoHandFocus=)
    add("Armas", u8"Gatilho: histerese", offOn(), [] { return vrTriggerHysteresisOn() ? 1u : 0u; },
      [] (uint32_t v) { vrSetTriggerHysteresis(v != 0, "the VR menu"); g_options.triggerHysteresis = v ? 1 : 0; });
    add("Armas", u8"M\u00E3os: suavizar tremor", offOn(), [] { return vrHandSmoothingOn() ? 1u : 0u; },
      [] (uint32_t v) { vrSetHandSmoothing(v != 0, "the VR menu"); g_options.handSmoothing = v ? 1 : 0; });
    add("Armas", u8"Duas m\u00E3os: foco na mira", offOn(), [] { return vrTwoHandFocusOn() ? 1u : 0u; },
      [] (uint32_t v) { vrSetTwoHandFocus(v != 0, "the VR menu"); g_options.twoHandFocus = v ? 1 : 0; });
    add("Armas", AimAngleText, names(AimAngleNames, VrAimAngleSteps),
      [] { return std::min(profile().aimAngle, VrAimAngleSteps - 1); }, [] (uint32_t v) { profile().aimAngle = v; });
    add("Armas", ReloadText, { page(ReloadOffText), page(ReloadOnText) },
      [] { return g_options.manualReload ? 1u : 0u; }, [] (uint32_t v) { g_options.manualReload = v != 0; });
    {
      static constexpr uint32_t MeleeDamages[] = { 25, 40, 50, 60, 75, 100, 125, 150 };
      std::vector<std::string> percents;

      for (uint32_t percent : MeleeDamages)
        percents.push_back(std::to_string(percent) + "%");

      add("Armas", "Dano corpo a corpo", percents, [] {
        uint32_t best = 0;

        for (uint32_t i = 0; i < std::size(MeleeDamages); i++) {
          if (std::abs(int(MeleeDamages[i]) - int(g_options.meleeDamage)) < std::abs(int(MeleeDamages[best]) - int(g_options.meleeDamage)))
            best = i;
        }

        return best;
      }, [] (uint32_t v) { g_options.meleeDamage = MeleeDamages[std::min<uint32_t>(v, uint32_t(std::size(MeleeDamages)) - 1)]; });
    }
    add("Armas", MeleeTiltText, names(MeleeTiltNames, VrMeleeTiltSteps),
      [] { return std::min(g_options.meleeTilt, VrMeleeTiltSteps - 1); }, [] (uint32_t v) { g_options.meleeTilt = v; });
    // 07/12 (spidy0712; vr_punch_feel.cpp, lógica adaptada de SpidyVR, GPL-3.0): the punch's weight; saved (PunchInward=, HitStop=, MeleeHapticByForce=)
    add("Armas", u8"Soco: só golpes para dentro", offOn(), [] { return vrPunchInwardOn() ? 1u : 0u; },
      [] (uint32_t v) { vrPunchInwardSet(v != 0, "the VR menu"); g_options.punchInward = v ? 1 : 0; });
    add("Armas", u8"Pausa de impacto no golpe", offOn(), [] { return vrHitStopOn() ? 1u : 0u; },
      [] (uint32_t v) { vrHitStopSet(v != 0, "the VR menu"); g_options.hitStop = v ? 1 : 0; });
    add("Armas", u8"Vibração do golpe pela força", offOn(), [] { return vrMeleeHapticByForceOn() ? 1u : 0u; },
      [] (uint32_t v) { vrMeleeHapticByForceSet(v != 0, "the VR menu"); g_options.meleeHapticForce = v ? 1 : 0; });
    // 07/12 (combo0712; vr_punch_feel.cpp, lógica adaptada de SpidyVR, GPL-3.0): the combo with its finisher and the hit's effects; saved
    // (PunchCombo=, PunchFinisherKnockdown=, PunchImpactSound=, PunchImpactFx=, HitStopStrength= in percent)
    {
      static constexpr uint32_t StopStrengths[] = { 50, 75, 100, 125, 150, 175, 200 };
      std::vector<std::string> strengths;

      for (uint32_t percent : StopStrengths)
        strengths.push_back(str::format("x", percent / 100, ",", percent % 100 < 10 ? "0" : "", percent % 100));

      add("Armas", u8"Pausa de impacto: força", strengths, [] {
        int32_t now = int32_t(vrHitStopStrength() * 100.0f + 0.5f);
        uint32_t best = 0;

        for (uint32_t i = 0; i < std::size(StopStrengths); i++) {
          if (std::abs(int32_t(StopStrengths[i]) - now) < std::abs(int32_t(StopStrengths[best]) - now))
            best = i;
        }

        return best;
      }, [] (uint32_t v) {
        uint32_t percent = StopStrengths[std::min<uint32_t>(v, uint32_t(std::size(StopStrengths)) - 1)];
        vrHitStopStrengthSet(float(percent) / 100.0f, "the VR menu");
        g_options.hitStopStrength = int32_t(percent);
      });
    }
    add("Armas", u8"Soco: combo com finalizador", offOn(), [] { return vrPunchComboOn() ? 1u : 0u; },
      [] (uint32_t v) { vrPunchComboSet(v != 0, "the VR menu"); g_options.punchCombo = v ? 1 : 0; });
    add("Armas", u8"Finalizador derruba", offOn(), [] { return vrPunchFinisherKnockdownOn() ? 1u : 0u; },
      [] (uint32_t v) { vrPunchFinisherKnockdownSet(v != 0, "the VR menu"); g_options.punchFinisherKnockdown = v ? 1 : 0; });
    add("Armas", u8"Soco: som de impacto forte", offOn(), [] { return vrPunchImpactSoundOn() ? 1u : 0u; },
      [] (uint32_t v) { vrPunchImpactSoundSet(v != 0, "the VR menu"); g_options.punchImpactSound = v ? 1 : 0; });
    add("Armas", u8"Soco: efeito no impacto", offOn(), [] { return vrPunchImpactFxOn() ? 1u : 0u; },
      [] (uint32_t v) { vrPunchImpactFxSet(v != 0, "the VR menu"); g_options.punchImpactFx = v ? 1 : 0; });
    // 12/11 tidy: the slow-motion camera lives in Armas (its own tab is gone)
    add("Armas", u8"Câmera do último tiro",
      { page("Desligada"), page("No NPC"), page("Na bala"), page("Zoom no alvo"), page("Sorteada") },
      [] { return std::min(g_options.vatsCamera, 4u); }, [] (uint32_t v) { g_options.vatsCamera = v; });
    // 06/12 (user: the Native Bullet Time add-on copied, ours kept to choose; vr_bullet_time_addon.cpp): saved (BulletTimeMode=, BulletTimeButton=)
    // 06/12 d (user: the Wrist Boy add-on, vr_bullet_time_wrist.cpp): a third mode
    add("Armas", u8"Câmera lenta: modo", { page("Nossa"), page("Igual ao add-on"), page("Pulso (Wrist Boy)") }, [] { return vrBulletTimeMode(); },
      [] (uint32_t v) { vrBulletTimeSetMode(v, "the VR menu"); g_options.bulletTimeMode = int32_t(std::min(v, 2u)); });
    add("Armas", u8"Câmera lenta: botão", { page("Analógico direito"), page("B direito (pulo no analógico direito)") },
      [] { return vrBulletTimeButton(); },
      [] (uint32_t v) { vrBulletTimeSetButton(v, "the VR menu"); g_options.bulletTimeButton = int32_t(std::min(v, 1u)); });
    // 06/12 d (the Wrist Boy add-on's wrist slow motion, any mode): saved (BulletTimeWrist=)
    add("Armas", u8"Câmera lenta no pulso", offOn(), [] { return vrBulletTimeWristRow() ? 1u : 0u; },
      [] (uint32_t v) { vrBulletTimeWristSetRow(v != 0, "the VR menu"); g_options.bulletTimeWrist = v ? 1 : 0; });
    // 06/12 (user: MODWVR's Gun Rattle add-on; vr_gun_rattle.cpp): a firearm shaken rattles; saved (GunRattle=)
    add("Armas", u8"Barulho da arma ao sacudir", offOn(), [] { return vrGunRattleOn() ? 1u : 0u; },
      [] (uint32_t v) { vrSetGunRattleOn(v != 0, "the VR menu"); g_options.gunRattle = v ? 1 : 0; });
    // 06/12 (user: "all my guns' bullets fly as the VSS's"; vr_weapon_hand.cpp, d3d9.vrRealBullets): saved (RealBullets=)
    add("Armas", u8"Balas de verdade", offOn(), [] { return vrRealBulletsOn() ? 1u : 0u; },
      [] (uint32_t v) { vrSetRealBullets(v != 0, "the VR menu"); g_options.realBullets = v ? 1 : 0; });
    // 07/12 (armasolta0712; vr_gun_loose.cpp, do mod de VR do Cyberpunk, MIT; d3d9.vrLooseGun): a arma de fogo largada voa solta com física,
    // pega no ar, volta ao coldre; saved (LooseGun=)
    add("Armas", u8"Arma solta com física", offOn(), [] { return vrLooseGunOn() ? 1u : 0u; },
      [] (uint32_t v) { vrSetLooseGunOn(v != 0, "the VR menu"); g_options.looseGun = v ? 1 : 0; });
    // 07/12 (npcfrente0712; user: "os npcs ... ficam indo para o lado"; vr_melee_ai.cpp, d3d9.vrMeleeAiFaceOn): a melee NPC's
    // dodge left / right not taken; saved (MeleeAiFaceOn=)
    add("Armas", u8"NPCs lutam de frente", offOn(), [] { return vrMeleeAiFaceOn() ? 1u : 0u; },
      [] (uint32_t v) { vrMeleeAiSetFaceOn(v != 0, "the VR menu"); g_options.meleeAiFaceOn = v ? 1 : 0; });
    // 06/12 (user: "the tracer has to be THICKER"; d3d9.vrTracerWidth): the shot tracers' thickness; saved (TracerWidth=, 1-4)
    add("Armas", u8"Rastro das balas: espessura", { page(u8"Fino"), page(u8"Médio"), page(u8"Grosso"), page(u8"Muito grosso") },
      [] { return uint32_t(std::clamp(int32_t(vrTracerWidth() + 0.5f), 1, 4) - 1); },
      [] (uint32_t v) { vrSetTracerWidth(float(v + 1), -1.0f, "the VR menu"); g_options.tracerWidth = int32_t(v + 1); });
    // 06/12 b (user: "the VSS's looks strange: it should be SLOWER"; d3d9.vrTracerLength): the streak behind a flying bullet; saved
    // (TracerLength=, 1-3)
    add("Armas", u8"Rastro das balas: comprimento", { page(u8"Curto (1 m)"), page(u8"Médio (3 m)"), page(u8"Longo") },
      [] { return uint32_t(std::clamp(vrTracerLength(), 1, 3) - 1); },
      [] (uint32_t v) { vrSetTracerLength(int32_t(v + 1), "the VR menu"); g_options.tracerLength = int32_t(v + 1); });

    // Ajustes: the editors of where things sit in the hands
    add("Ajustes", GripEditText, offOn(), [] { return g_options.gripEdit ? 1u : 0u; }, [] (uint32_t v) { g_options.gripEdit = v != 0; });
    add("Ajustes", MeleeEditText, offOn(), [] { return g_options.meleeGripEdit ? 1u : 0u; }, [] (uint32_t v) { g_options.meleeGripEdit = v != 0; });
    add("Ajustes", HoldEditText, offOn(), [] { return g_options.holdEdit ? 1u : 0u; }, [] (uint32_t v) { g_options.holdEdit = v != 0; });
    // 12/11 tidy: the lying-down rows (the mode itself, "Deitar", stays in Movimento)
    {
      static std::vector<std::string> heights, aheads;

      if (heights.empty()) {
        for (uint32_t i = 0; i < 15; i++)
          heights.push_back(str::format(20 + 5 * i, " cm"));

        for (uint32_t i = 0; i < 13; i++) {
          int cm = -30 + 5 * int(i);
          aheads.push_back(cm == 0 ? std::string("0") : str::format(cm > 0 ? "+" : "", cm, " cm"));
        }
      }

      add("Ajustes", u8"Deitado: altura da câmera", heights,
        [] { return std::min(g_options.lieEyeHeight, 14u); }, [] (uint32_t v) { g_options.lieEyeHeight = std::min(v, 14u); });
      add("Ajustes", u8"Deitado: câmera p/ frente/trás", aheads,
        [] { return std::min(g_options.lieEyeAhead, 12u); }, [] (uint32_t v) { g_options.lieEyeAhead = std::min(v, 12u); });
      add("Ajustes", u8"Deitado: velocidade das pernas", { page("25%"), page("50%"), page("75%"), page("100%") },
        [] { return std::min(g_options.lieLegSpeed, 3u); }, [] (uint32_t v) { g_options.lieLegSpeed = std::min(v, 3u); });
      add("Ajustes", u8"Deitado: pernas de lado ao andar", { page("0%"), page("25%"), page("50%"), page("75%"), page("100%") },
        [] { return std::min(g_options.lieLegSide, 4u); }, [] (uint32_t v) { g_options.lieLegSide = std::min(v, 4u); });
    }

    // Visual
    {
      std::vector<std::string> percents;

      for (uint32_t percent : RenderScalePercents)
        percents.push_back(std::to_string(percent) + "%");

      // The nearest step to the choice saved, or to dxvk.conf's
      (void) percents;

      // 19/11 (as MODWVR's Resolution): FSR 3.1's output as a percentage of the eye's area, its pixels beside each step
      std::vector<std::string> areas;
      uint32_t eyeW = 0, eyeH = 0;
      bool known = vrRecommendedEye(eyeW, eyeH);
      bool fsr3 = vrGameIniFsr3();
      float mode = VrFsr3Scales[std::min(g_options.fsr3Quality, VrFsr3QualitySteps - 1)];

      for (uint32_t percent : VrFsr3AreaPercents) {
        std::string text = std::to_string(percent) + "%";

        if (known) {
          double side = std::sqrt(double(percent) / 100.0);
          // 19/11: FSR 3.1: drawn at the mode of an output that size; FSR 1: drawn that size, the eye the headset's
          // 27/11: FSR 1 above 100 % with d3d9.vrSubmitFullSize: the eye the size drawn
          bool big = fsr3 || (vrSubmitFullSizeWanted() && side > 1.0);
          long ow = big ? std::lround(eyeW * side) : long(eyeW), oh = big ? std::lround(eyeH * side) : long(eyeH);
          long dw = fsr3 ? std::lround(ow * mode) : std::lround(eyeW * side), dh = fsr3 ? std::lround(oh * mode) : std::lround(eyeH * side);
          text += vrMenuEnglish() ? str::format("  draws ", dw, "x", dh, " -> eye ", ow, "x", oh)
                                  : str::format("  desenha ", dw, "x", dh, " -> olho ", ow, "x", oh);
        }

        // 05/12 round 8 (perf-0512): the fps this row would give, from his own measured minutes (FSR 1 only)
        if (!fsr3)
          text += vrStatsAreaEstimate(percent);

        areas.push_back(text);
      }

      add(fsr3 ? Fsr3TabImage : Fsr1TabImage, fsr3 ? Fsr3AreaText : Fsr1AreaText, areas,
        [] { return std::min(g_options.fsr3Area, VrFsr3AreaSteps - 1); },
        [] (uint32_t v) { g_options.fsr3Area = std::min(v, VrFsr3AreaSteps - 1); g_options.fsr3AreaSet = true; });
    }

    // 19/11 (user: FSR 3.1 approved; the rows past the 9th of the Visual tab were never shown, vr_quick_menu.cpp MostRows):
    // FSR 3.1's rows, the extra CAS, the colour, foliage and black dots on a tab of their own (Resolution first, above),
    // the finer ones on a second
    // 19/11 (user back on FSR 1 while FSR 3.1's wobble is found): FSR 3.1's rows only with d3d9.vrFsr3 = True, else FSR 1's
    if (!vrGameIniFsr3()) {
      add(Fsr1TabImage, Fsr1AntiAliasText, names(Fsr1AntiAliasNames, VrAntiAliasingSteps),
        [] { return std::min(g_options.antiAliasing, VrAntiAliasingSteps - 1); }, [] (uint32_t v) { g_options.antiAliasing = v; });
      add(Fsr1TabImage, SharpenModeText, names(SharpenModeNames, VrSharpenModeCount),
        [] { return std::min(g_options.sharpenMode, VrSharpenModeCount - 1); }, [] (uint32_t v) { g_options.sharpenMode = v; });
      add(Fsr1TabImage, FsrSharpnessText, names(FsrSharpnessNames, VrFsrSharpnessSteps),
        [] { return std::min(g_options.fsrSharpness, VrFsrSharpnessSteps - 1); }, [] (uint32_t v) { g_options.fsrSharpness = v; });
      add(Fsr1TabImage, FsrContrastText, names(FsrContrastNames, VrFsrContrastSteps),
        [] { return std::min(g_options.fsrContrast, VrFsrContrastSteps - 1); }, [] (uint32_t v) { g_options.fsrContrast = v; });
      add(Fsr1TabImage, CasStrengthText, names(CasStrengthNames, VrCasStrengthSteps),
        [] { return std::min(g_options.casStrength, VrCasStrengthSteps - 1); }, [] (uint32_t v) { g_options.casStrength = v; });
      add(Fsr1TabImage, ColourCoolText, names(ColourCoolNames, VrColourCoolSteps),
        [] { return std::min(g_options.colourCool, VrColourCoolSteps - 1); }, [] (uint32_t v) { g_options.colourCool = v; });
      // 22/11 (user: "remove the fog? daytime is the worst")
      add(Fsr1TabImage, FogLevelText, names(FogLevelNames, VrFogSteps),
        [] { return std::min(g_options.fogLevel, VrFogSteps - 1); }, [] (uint32_t v) { g_options.fogLevel = v; });
      add(Fsr1TabImage, ColourSaturationText, names(ColourSaturationNames, VrColourSaturationSteps),
        [] { return std::min(g_options.colourSaturation, VrColourSaturationSteps - 1); }, [] (uint32_t v) { g_options.colourSaturation = v; });
    } else {
    add(Fsr3TabImage, Fsr3QualityText, names(Fsr3QualityNames, VrFsr3QualitySteps),
      [] { return std::min(g_options.fsr3Quality, VrFsr3QualitySteps - 1); }, [] (uint32_t v) { g_options.fsr3Quality = v; });
    add(Fsr3TabImage, Fsr3MsaaText, names(Fsr3MsaaNames, VrFsr3MsaaSteps),
      [] { return std::min(g_options.fsr3Msaa, VrFsr3MsaaSteps - 1); }, [] (uint32_t v) { g_options.fsr3Msaa = v; });
    add(Fsr3TabImage, Fsr3SharpenText, names(OnOffNames3, 2),
      [] { return g_options.fsr3SharpenOn ? 1u : 0u; }, [] (uint32_t v) { g_options.fsr3SharpenOn = v != 0; });
    add(Fsr3TabImage, Fsr3SharpnessText, names(Fsr3SharpnessNames, VrFsr3SharpnessSteps),
      [] { return std::min(g_options.fsr3Sharpness, VrFsr3SharpnessSteps - 1); }, [] (uint32_t v) { g_options.fsr3Sharpness = v; });
    add(Fsr3TabImage, Fsr3ExtraCasText, names(Fsr3ExtraCasNames, VrFsr3ExtraCasSteps),
      [] { return std::min(g_options.fsr3ExtraCas, VrFsr3ExtraCasSteps - 1); }, [] (uint32_t v) { g_options.fsr3ExtraCas = v; });
    add(Fsr3TabImage, ColourCoolText, names(ColourCoolNames, VrColourCoolSteps),
      [] { return std::min(g_options.colourCool, VrColourCoolSteps - 1); }, [] (uint32_t v) { g_options.colourCool = v; });
    add(Fsr3TabImage, ColourSaturationText, names(ColourSaturationNames, VrColourSaturationSteps),
      [] { return std::min(g_options.colourSaturation, VrColourSaturationSteps - 1); }, [] (uint32_t v) { g_options.colourSaturation = v; });
    add(Fsr3TabImage, Fsr3SoftAlphaText, names(OnOffNames3, 2),
      [] { return g_options.fsr3SoftAlpha ? 1u : 0u; }, [] (uint32_t v) { g_options.fsr3SoftAlpha = v != 0; });
    add(Fsr3TabImage, Fsr3HandMotionText, names(OnOffNames3, 2),
      [] { return g_options.fsr3HandMotion ? 1u : 0u; }, [] (uint32_t v) { g_options.fsr3HandMotion = v != 0; });
    add(Fsr3TabImage, Fsr3TransparencyText, names(Fsr3TransparencyNames, VrFsr3TransparencySteps),
      [] { return std::min(g_options.fsr3Transparency, VrFsr3TransparencySteps - 1); }, [] (uint32_t v) { g_options.fsr3Transparency = v; });
    add(Fsr3TabImage, Fsr3CleanDotsText, names(OnOffNames3, 2),
      [] { return g_options.fsr3CleanDots ? 1u : 0u; }, [] (uint32_t v) { g_options.fsr3CleanDots = v != 0; });
    add(Fsr3TabImage, Fsr3MipBiasText, names(Fsr3MipBiasNames, VrFsr3MipBiasSteps),
      [] { return std::min(g_options.fsr3MipBias, VrFsr3MipBiasSteps - 1); }, [] (uint32_t v) { g_options.fsr3MipBias = v; });
    add(Fsr3TabImage, Fsr3ReactiveText, names(Fsr3ReactiveNames, VrFsr3ReactiveSteps),
      [] { return std::min(g_options.fsr3Reactive, VrFsr3ReactiveSteps - 1); }, [] (uint32_t v) { g_options.fsr3Reactive = v; });
    add(Fsr3TabImage, Fsr3NearText, names(Fsr3NearNames, VrFsr3NearSteps),
      [] { return std::min(g_options.fsr3Near, VrFsr3NearSteps - 1); }, [] (uint32_t v) { g_options.fsr3Near = v; });
    add(Fsr3TabImage, Fsr3JitterText, names(OnOffNames3, 2),
      [] { return g_options.fsr3Jitter ? 1u : 0u; }, [] (uint32_t v) { g_options.fsr3Jitter = v != 0; });
    add(Fsr3TabImage, Fsr3VelocityText, names(Fsr3VelocityNames, VrFsr3VelocitySteps),
      [] { return std::min(g_options.fsr3Velocity, VrFsr3VelocitySteps - 1); }, [] (uint32_t v) { g_options.fsr3Velocity = v; });
    add(Fsr3TabImage, Fsr3ResetText, names(OnOffNames3, 2),
      [] { return g_options.fsr3ResetOnJump ? 1u : 0u; }, [] (uint32_t v) { g_options.fsr3ResetOnJump = v != 0; });
    }
    add("Visual", ScopeTintText, names(ScopeTintNames, VrScopeTintCount),
      [] { return std::min(g_options.scopeTint, VrScopeTintCount - 1); }, [] (uint32_t v) { g_options.scopeTint = v; });
    add("Visual", ScopeMarkText, names(ScopeMarkNames, VrScopeMarkCount),
      [] { return std::min(g_options.scopeMark, VrScopeMarkCount - 1); }, [] (uint32_t v) { g_options.scopeMark = v; });
    // 05/12 (user: "the MODWVR add-on night-vision, with OUR night vision"): on / off for this session (also the right temple + A), its picture
    add("Visual", NightVisionText, names(NightVisionOnNames, 2), [] { return vrNightVisionOn() ? 1u : 0u; },
      [] (uint32_t v) { vrNightVisionSet(v != 0, "the VR menu"); });
    add("Visual", NightVisionModeText, names(NightVisionModeNames, VrNightVisionModeCount),
      [] { return std::min(g_options.nightVisionMode, VrNightVisionModeCount - 1); }, [] (uint32_t v) { g_options.nightVisionMode = v; });
    // 05/12 (user: "the binoculars ... add this night-vision fusion to them as well")
    add("Visual", BinocularMarkText, names(ScopeMarkNames, VrScopeMarkCount),
      [] { return std::min(g_options.binocularMark, VrScopeMarkCount - 1); }, [] (uint32_t v) { g_options.binocularMark = v; });
    // 01/12 (MODWVR 1.2 "Fov Render": FSR 1's EASU only inside a window, the rest a plain stretch; d3d9.vrFovRender, this row for the session)
    {
      std::vector<std::string> fovNames;

      for (int32_t p = 0; p <= 100; p += 5)
        fovNames.push_back(p == 0 ? std::string("0% (desligado)") : std::to_string(p) + "%");

      add("Visual", u8"Fov Render", fovNames, [] { return uint32_t(std::clamp(vrFsrFovRender() / 5, 0, 20)); },
        [] (uint32_t v) { vrFsrSetFovRender(int32_t(std::min(v, 20u)) * 5, "the VR menu"); g_options.fovRender = int32_t(std::min(v, 20u)) * 5; });
    }
    // 01/12 (MODWVR 1.2 "Frame Gen" stage 1: our pacer thread; d3d9.vrFrameGen, this row for the session, applied at the next frame)
    // 02/12 (6fd3 log: the row turned the dead OpenComposite-era V2 on): with the OpenXR backend the row is the OpenXR frame gen
    // 05/12 (fsr-certo-0512; user: compare FSR 3.1 done the MODWVR way with today's FSR 1 + MSAA): the image mode and the temporal quality,
    // saved in vr_options.ini (ImageMode / ImageQuality), from the next start of the game (its MSAA and the eyes' sizes are made at its start)
    // 05/12 build A (user: FSR 3.1 temporal rejected for good, "horrivel"): both rows only with dxvk.conf's d3d9.vrImageModeAllow=True
    if (vrGameIniImageModeAllowed()) {
    add("Visual", u8"Imagem: modo (ao reabrir)", { page(u8"FSR 1 + MSAA (atual)"), page(u8"FSR 3.1 temporal (teste)") },
      [] { return uint32_t(g_options.imageMode >= 0 ? g_options.imageMode : vrGameIniImageMode()) ? 1u : 0u; },
      [] (uint32_t v) {
        g_options.imageMode = v ? 1 : 0;
        Logger::info(str::format("VR: Image mode chosen in the VR menu: ", v ? "FSR 3.1 temporal the MODWVR way (test)" : "FSR 1 + MSAA",
          " - from the next start of the game (now: ", vrGameIniImageMode() == 1 ? "FSR 3.1 temporal" : "FSR 1 + MSAA", ")"));
      });
    add("Visual", u8"Imagem: qualidade do FSR 3.1 (ao reabrir)", { page(u8"Qualidade (1,5)"), page(u8"Equilibrado (1,7)"), page(u8"Desempenho (2,0)") },
      [] { return uint32_t(std::clamp(g_options.imageQuality >= 0 ? g_options.imageQuality : int32_t(vrGameIniImageQuality()), 0, 2)); },
      [] (uint32_t v) {
        g_options.imageQuality = int32_t(std::min(v, 2u));
        Logger::info(str::format("VR: Image quality chosen in the VR menu: FSR 3.1 ", v == 0 ? "Quality 1.5" : v == 1 ? "Balanced 1.7" : "Performance 2.0",
          " - from the next start of the game"));
      });
    }
    // 05/12 stage 1 (dlss-helper-analise.md; user: FSR 4 in the menu now): the 64-bit host's upscaler, an experiment he switches on himself;
    // from the next start (the game's MSAA and the eyes' sizes are made at its start); saved in vr_options.ini
    // 05/12 round 5 (user: FSR 3 looked better than 4): + FSR 3.1 through the host (stored 3, shown second)
    add("Visual", u8"Upscaler externo (teste, ao reabrir)", { page(u8"Desligado"), page(u8"FSR 3.1 (AMD)"), page(u8"FSR 4 (AMD)"), page(u8"DLSS (NVIDIA)") },
      [] {
        static const uint32_t shown[4] = { 0, 2, 3, 1 };   // stored -> row
        return shown[std::clamp(g_options.upscalerHost >= 0 ? g_options.upscalerHost : int32_t(vrGameIniUpscalerHost()), 0, 3)];
      },
      [] (uint32_t v) {
        static const int32_t stored[4] = { 0, 3, 1, 2 };   // row -> stored
        static const char* const names[4] = { "off", "FSR 3.1 (AMD)", "FSR 4 (AMD)", "DLSS (NVIDIA)" };
        int32_t now = vrGameIniUpscalerHost();
        g_options.upscalerHost = stored[std::min(v, 3u)];
        Logger::info(str::format("VR: Upscaler host chosen in the VR menu: ", names[std::min(v, 3u)], " - from the next start of the game (now: ",
          now == 0 ? "off" : now == 1 ? "FSR 4" : now == 3 ? "FSR 3.1" : "DLSS", ")"));
      });
    // 05/12 quality round: + native AA 1.0 and ultra quality 1.3 (stored 3 / 4 so older files keep their meaning), shown from the sharpest
    add("Visual", u8"Upscaler externo: qualidade (ao reabrir)", { page(u8"AA nativo (1,0)"), page(u8"Ultra qualidade (1,3)"), page(u8"Qualidade (1,5)"),
                                                                  page(u8"Equilibrado (1,7)"), page(u8"Desempenho (2,0)") },
      [] {
        static const uint32_t shown[5] = { 2, 3, 4, 0, 1 };   // stored -> row
        return shown[std::clamp(g_options.upscalerHostQuality >= 0 ? g_options.upscalerHostQuality : int32_t(vrGameIniUpscalerHostQuality()), 0, 4)];
      },
      [] (uint32_t v) {
        static const int32_t stored[5] = { 3, 4, 0, 1, 2 };   // row -> stored
        static const char* const names[5] = { "Native AA 1.0", "Ultra Quality 1.3", "Quality 1.5", "Balanced 1.7", "Performance 2.0" };
        g_options.upscalerHostQuality = stored[std::min(v, 4u)];
        Logger::info(str::format("VR: Upscaler host quality chosen in the VR menu: ", names[std::min(v, 4u)], " - from the next start of the game"));
      });
    add("Visual", u8"Upscaler externo: sa\u00EDda (ao reabrir)", { page(u8"Autom\u00E1tica (~70% da \u00E1rea)"), page(u8"Tamanho do olho"), page(u8"A Resolu\u00E7\u00E3o do menu") },
      [] { return uint32_t(std::clamp(g_options.upscalerHostOutput >= 0 ? g_options.upscalerHostOutput : int32_t(vrGameIniUpscalerHostOutput()), 0, 2)); },
      [] (uint32_t v) {
        g_options.upscalerHostOutput = int32_t(std::min(v, 2u));
        Logger::info(str::format("VR: Upscaler host output chosen in the VR menu: ", v == 0 ? "automatic (~70 % of the eye's area)" : v == 1 ? "the eye's size" : "the menu's Resolution",
          " - from the next start of the game"));
      });
    // 05/12 quality round: FSR 4's own sharpening (RCAS), live; the extra CAS row stays separate (it runs after this one)
    add("Visual", u8"Nitidez do upscaler externo", { page(u8"Desligada"), page(u8"Suave (0,25)"), page(u8"M\u00E9dia (0,5)"), page(u8"Forte (0,75)"),
                                                     page(u8"M\u00E1xima (1,0)") },
      [] { return uint32_t(std::clamp(g_options.upscalerHostSharpness >= 0 ? g_options.upscalerHostSharpness : 2, 0, 4)); },
      [] (uint32_t v) {
        static const float values[5] = { 0.0f, 0.25f, 0.5f, 0.75f, 1.0f };
        g_options.upscalerHostSharpness = int32_t(std::min(v, 4u));
        vrFsr2SetHostSharpness(values[std::min(v, 4u)]);
      });
    // 08/12 (fsr4-0812; user: "veja o FSR 4 dele ... tem que fazer EXATAMENTE igual o dele"): MODWVR's image: FSR 4 through the 64-bit host, the
    // game's MSAA off, his resolution (% a side of his eye, area-equivalent on ours) and ratio, the Fov Render window; from the next start
    add("Visual", u8"Imagem: como o MODWVR (FSR 4)", { page(u8"Desligado"), page(u8"Ligado (ao reabrir)") },
      [] { return (g_options.modwvrImage >= 0 ? g_options.modwvrImage == 1 : vrGameIniModwvrImage()) ? 1u : 0u; },
      [] (uint32_t v) {
        g_options.modwvrImage = v ? 1 : 0;
        Logger::info(str::format("VR: Image chosen in the VR menu: 'Imagem: como o MODWVR (FSR 4)' ", v ? "ON" : "OFF", " - from the next start of the game (now: ",
          vrGameIniModwvrImage() ? "on" : "off", ")"));
      });
    {
      std::vector<std::string> resNames;

      for (int32_t p = 100; p <= 275; p += 5)
        resNames.push_back(std::to_string(p) + "%");

      add("Visual", u8"Imagem MODWVR: resolução (ao reabrir)", resNames,
        [] { return uint32_t(std::clamp(((g_options.modwvrImageRes > 0 ? g_options.modwvrImageRes : vrGameIniModwvrImageRes()) - 100) / 5, 0, 35)); },
        [] (uint32_t v) {
          g_options.modwvrImageRes = 100 + int32_t(std::min(v, 35u)) * 5;
          Logger::info(str::format("VR: Image chosen in the VR menu: MODWVR resolution ", g_options.modwvrImageRes, " % a side - from the next start of the game"));
        });
    }
    add("Visual", u8"Imagem MODWVR: qualidade (ao reabrir)", { page(u8"Qualidade (1,5)"), page(u8"Equilibrado (1,7)"), page(u8"Desempenho (2,0)") },
      [] { return uint32_t(std::clamp(g_options.modwvrImageQuality >= 0 ? g_options.modwvrImageQuality : vrGameIniModwvrImageQuality(), 0, 2)); },
      [] (uint32_t v) {
        g_options.modwvrImageQuality = int32_t(std::min(v, 2u));
        Logger::info(str::format("VR: Image chosen in the VR menu: MODWVR quality ", v == 0 ? "Quality 1.5" : v == 1 ? "Balanced 1.7" : "Performance 2.0",
          " - from the next start of the game"));
      });
    // 05/12 round 6b (user: VD's SSW gave delayed pictures and artifacts): under SSW only real new frames, waited for (any image path)
    add("Visual", u8"Virtual Desktop SSW: compat\u00EDvel", offOn(), [] { return g_options.sswCompatible > 0 ? 1u : 0u; },
      [] (uint32_t v) {
        g_options.sswCompatible = v ? 1 : 0;
        vrOpenXrSetSswCompatible(v != 0);
      });
    add("Visual", u8"Frame Gen", offOn(), [] { return frameGenOn() ? 1u : 0u; }, [] (uint32_t v) { frameGenSet(v != 0, "the VR menu"); });
    // 05/12 (user: MODWVR's game settings, each one alone, off by default; vr_game_settings.cpp): MODWVR 1.2's forced values, held in
    // play and with the Pip-Boy, put back in menus and loads; what the game reads only at start is certain after reopening it
    {
      static const char* const labels[5] = {
        u8"Jogo MODWVR: sombras (certo ao reabrir)",
        u8"Jogo MODWVR: reflexo da \u00E1gua (certo ao reabrir)",
        u8"Jogo MODWVR: decalques 10 por quadro (certo ao reabrir)",
        u8"Jogo MODWVR: dist\u00E2ncias de LOD (mais longe; certo ao reabrir)",
        u8"Jogo MODWVR: carga 1 ms por quadro" };

      for (uint32_t i = 0; i < 5; i++) {
        add("Visual", labels[i], offOn(), [i] { return vrModwvrGameItemOn(VrModwvrGameItem(i)) ? 1u : 0u; },
          [i] (uint32_t v) { g_options.modwvrGame[i] = v ? 1 : 0; vrModwvrGameChanged(VrModwvrGameItem(i), v != 0, "the VR menu"); });
      }

      // 06/12 round 15 (perf-0512; 060055: the shadow pass 60-66 ms with 20 actors' shadows before his 3 MARKs): the actors' shadow count, live
      // 06/12 round 16: with the game's shadows off the row says so (nothing to lower)
      if (vrGameShadowsOff())
        add("Visual", u8"Sombras de personagens", { page(u8"sem efeito: o jogo est\u00E1 com sombras desligadas") }, [] { return 0u; }, [] (uint32_t) { });
      else
        add("Visual", u8"Sombras de personagens", { page(u8"Todas (jogo)"), page("12"), page("8"), page("4"), page("2"), page("Desligadas") },
          [] { return uint32_t(std::clamp(g_options.actorShadows, 0, 5)); },
          [] (uint32_t v) { g_options.actorShadows = int32_t(std::min(v, 5u)); notifyChanged(); });
    }
    // 01/12 (OpenXR backend X1): which backend runs; only shown, d3d9.vrBackend (openvr / openxr) in dxvk.conf, the game restarted to change it
    {
      std::string backendName = VrSystem::get() ? std::string(VrSystem::get()->backend().name()) : std::string("?");
      add("Visual", u8"Backend (trocar: dxvk.conf + reiniciar)", { backendName + u8" (d3d9.vrBackend; muda só reiniciando o jogo)" }, [] { return 0u; },
        [] (uint32_t) { Logger::info("VR: Menu: the backend changes only with d3d9.vrBackend in dxvk.conf and a restart of the game"); });
    }
    // 01/12 (MODWVR 1.2's scope fixes: Red Glare, laser rifles, binoculars; d3d9.vrScopeModwvr12, this row for the session)
    add("Visual", u8"Lunetas MODWVR 1.2", offOn(), [] { return vrScopeModwvr12On() ? 1u : 0u; },
      [] (uint32_t v) { vrScopeSetModwvr12(v != 0, "the VR menu"); g_options.scopeModwvr12 = v ? 1 : 0; });   // 06/12: saved (ScopeModwvr12=)
    // 09/11 (user: "the blood on the screen optional")
    add("Visual", "Sangue na tela", offOn(), [] { return g_options.bloodOnScreen ? 1u : 0u; }, [] (uint32_t v) { g_options.bloodOnScreen = v != 0; });
    // 24/11 (user: choose this kind of blood; its drops cost FPS)
    add("Visual", u8"Sangue estilo MODWVR", offOn(), [] { return g_options.modwvrBlood ? 1u : 0u; }, [] (uint32_t v) { g_options.modwvrBlood = v != 0; });
    add("Visual", u8"Gotas de sangue", { page(u8"Alta"), page(u8"M\u00E9dia"), page(u8"Baixa"), page(u8"Desligadas") },
      [] { return std::min(g_options.bloodDrops, 3u); }, [] (uint32_t v) { g_options.bloodDrops = std::min(v, 3u); });

    // Pip-Boy
    add("Pip-Boy", PipBoySizeText, names(PipBoySizeNames, VrPipBoyScaleSteps),
      [] { return vrPipBoyScaleToStep(g_options.pipBoyScale); }, [] (uint32_t v) { g_options.pipBoyScale = vrPipBoyStepToScale(v); });
    add("Pip-Boy", LivePipBoyText, { page(LivePipBoyPausedText), page(LivePipBoyLiveText) },
      [] { return g_options.livePipBoy ? 1u : 0u; }, [] (uint32_t v) { g_options.livePipBoy = v != 0; });
    add("Pip-Boy", PipBoyFrontText, { page(PipBoyFrontWristText), page(PipBoyFrontAheadText) },
      [] { return g_options.pipBoyInFront ? 1u : 0u; }, [] (uint32_t v) { g_options.pipBoyInFront = v != 0; });
    // 06/12 (user: "Filthy Flashlight ... lanterna"; vr_flashlight.cpp): the Pip-Boy light as a lamp on the left knuckles
    add("Pip-Boy", u8"Lanterna no pulso", offOn(), [] { return g_options.flashlight ? 1u : 0u; }, [] (uint32_t v) { g_options.flashlight = v != 0; });
    add("Pip-Boy", u8"Lanterna: brilho", { page("0,7"), page("1,0"), page("1,3"), page("1,6"), page("2,0") },
      [] { return std::min(g_options.flashlightPower, 4u); }, [] (uint32_t v) { g_options.flashlightPower = std::min(v, 4u); });
    add("Pip-Boy", u8"Lanterna: alcance", { page("10 m"), page("15 m"), page("25 m"), page("35 m") },
      [] { return std::min(g_options.flashlightReach, 3u); }, [] (uint32_t v) { g_options.flashlightReach = std::min(v, 3u); });
    add("Pip-Boy", u8"Lanterna: abertura", { page(u8"20\u00B0"), page(u8"32\u00B0"), page(u8"45\u00B0"), page(u8"60\u00B0") },
      [] { return std::min(g_options.flashlightBeam, 3u); }, [] (uint32_t v) { g_options.flashlightBeam = std::min(v, 3u); });
    // 11/11 (user: "open it the moment I raise the wrist")
    add("Pip-Boy", u8"Abrir o Pip-Boy", { page(u8"Ao olhar para ele"), page(u8"Ao virar o pulso") },
      [] { return g_options.pipBoyWrist ? 1u : 0u; }, [] (uint32_t v) { g_options.pipBoyWrist = v != 0; });
    // 12/11 (user: walking with the Pip-Boy open, it must not take his buttons): open, it takes the sticks and buttons only with the
    // right hand near its screen; the left stick walks otherwise
    add("Pip-Boy", u8"Controles do Pip-Boy aberto", { page(u8"Sempre"), page(u8"Só com a mão direita perto") },
      [] { return g_options.pipBoyHandInput ? 1u : 0u; }, [] (uint32_t v) { g_options.pipBoyHandInput = v != 0; });
    // 05/12 (user: "going DOWN the Pip-Boy's items with the RIGHT stick it pulls to the RIGHT and changes TAB"): the menus' stick
    // dominant-axis lock (vr_controller_pad.cpp navigateLocked); the Pip-Boy's and every list's
    add("Pip-Boy", u8"Menus: travar eixo do analógico", { page(u8"Desligado"), page(u8"Normal"), page(u8"Forte") },
      [] { return uint32_t(vrPadMenuStickLock()); },
      [] (uint32_t v) { g_options.menuStickLock = int32_t(std::min(v, 2u)); vrPadSetMenuStickLockMenu(g_options.menuStickLock); });
    // 12/11 (user: "keep the last screen on the Pip-Boy's glass, to see it at a glance without opening it")
    add("Pip-Boy", u8"Tela fechada", { page(u8"Apagada"), page(u8"Última imagem") },
      [] { return g_options.pipBoyGlass ? 1u : 0u; }, [] (uint32_t v) { g_options.pipBoyGlass = v != 0; });
    // 12/11 (test, off by default): the closed glass shows the game's hidden Pip-Boy menu, live (vr_pipboy_always_on;
    // needs "Tela fechada" on "Última imagem")
    add("Pip-Boy", u8"Pip-Boy sempre ligado (teste)", offOn(),
      [] { return g_options.pipBoyAlwaysOn ? 1u : 0u; }, [] (uint32_t v) { g_options.pipBoyAlwaysOn = v != 0; });
    // 12/11 (user, the Pip-Boy 2500 awkward on the wrist: "a way to turn it and leave it where I want on the hand"): its
    // editor, for this session (the right grip at the Pip-Boy takes it, let go it is saved for that model, A puts its own
    // place back), and the model worn back to its own place
    add("Pip-Boy", u8"Ajustar posição do Pip-Boy", offOn(), [] { return vrPipBoyAdjustEdit() ? 1u : 0u; },
      [] (uint32_t v) { vrSetPipBoyAdjustEdit(v != 0); });
    add("Pip-Boy", u8"Posição do Pip-Boy: padrão deste modelo", { page(u8"Voltar ao padrão") }, [] { return 0u; },
      [] (uint32_t) { vrPipBoyAdjustResetCurrent(); });
    // 12/11 (user: the Pip-Boy 2500 is held, "pulled from the waist"): this model held in the hand (on the left hip, the
    // left grip takes it) or worn on the wrist; automatic: as its Pip-Boy Selection Menu ini says (Type=Handheld)
    add("Pip-Boy", u8"Este Pip-Boy fica", { page(u8"Automático (config do mod)"), page(u8"No pulso"), page(u8"Na mão (cintura)") },
      [] { return std::min(vrPipBoyTypeChoice(), 2u); }, [] (uint32_t v) { vrSetPipBoyTypeChoice(v); });
    // 12/11 tidy: the "Trocar Pip-Boy" row is gone (the Apparel "[ Trocar Pip-Boy ]" panel switches Pip-Boys)

    // Veículos: what is flown and what one falls from it with
    // 30/11 (user: a separate floating menu to call the vehicles): the vehicle menu (vr_vehicle_menu.cpp; also Y+A on foot)
    add(u8"Veículos", u8"Chamar veículo (menu)", { page(u8"Abrir (aponte e gatilho)") }, [] { return 0u; },
      [] (uint32_t) { vrVehicleMenuRequest("the VR menu's Veiculos tab"); });
    // 05/12 (user: "the mod's MOTORCYCLES are very STIFF to turn"): the mod's two-wheeler yaw feedback x2.5 / x4 (vr_drivables bikeAssistTick)
    add(u8"Veículos", u8"Motos do Drivables: ajuda na curva", { page(u8"Original"), page(u8"Média"), page(u8"Forte") },
      [] { return uint32_t(vrDrivablesBikeTurnAssistLevel()); },
      [] (uint32_t v) { g_options.bikeTurnAssist = int32_t(std::min(v, 2u)); vrDrivablesSetBikeTurnAssistMenu(g_options.bikeTurnAssist); });
    {
      static constexpr uint32_t CabinSizes[] = { 100, 85, 70, 60, 50, 40 };
      std::vector<std::string> percents;

      for (uint32_t percent : CabinSizes)
        percents.push_back(str::format(percent, " %"));

      add(u8"Veículos", "Cabine do Vertibird", percents, [] {
        uint32_t best = 0;

        for (uint32_t i = 0; i < std::size(CabinSizes); i++) {
          if (std::abs(int(CabinSizes[i]) - int(g_options.vertibirdCabin)) < std::abs(int(CabinSizes[best]) - int(g_options.vertibirdCabin)))
            best = i;
        }

        return best;
      }, [] (uint32_t v) { g_options.vertibirdCabin = CabinSizes[std::min<uint32_t>(v, uint32_t(std::size(CabinSizes)) - 1)]; });
      add(u8"Veículos", u8"Vertibird: modelo", { page(u8"Original (XRE)"), page(u8"MCassador escura"), page(u8"MCassador clássica"), page(u8"MCassador X-17"), page(u8"MCassador Branca"), page(u8"Falcão branco"), page(u8"Falcão mata"), page(u8"Falcão urbano"), page(u8"Gazelle (helicóptero)"), page(u8"Alouette II (helicóptero)"), page(u8"Trotter Fly (helicóptero)"), page(u8"Shark (helicóptero)"), page(u8"Little Bird (pessoal)"), page(u8"Apache (pessoal)"), page(u8"Jato VTOL (pessoal)") },
        [] { return std::min(g_options.vertibirdModel, 14u); }, [] (uint32_t v) { g_options.vertibirdModel = v; });
      // 05/12 build A (the personal Little Bird / Apache): their flight (the force model or our free flight), the stick in the hands; the
      // helicopters' (8-13) stick sensitivity and inverted nose (Forefront's own two settings)
      add(u8"Veículos", u8"Little Bird / Apache: voo", { page(u8"Livre (o de antes)"), page(u8"Forças (Forefront)") },
        [] { return g_options.heliFlightModel >= 0 ? uint32_t(g_options.heliFlightModel) : uint32_t(vrAircraftHeliFlightModelKey()); },
        [] (uint32_t v) { g_options.heliFlightModel = v ? 1 : 0; });
      // 05/12 A2 (user: "the nose comes back up by itself"): the levelling with the stick let go, off by default (the attitude held, as in the game)
      add(u8"Veículos", u8"Little Bird / Apache: nivelar sozinho", { page(u8"Desligado"), page(u8"Lento"), page(u8"Rápido") },
        [] { return uint32_t(std::clamp(g_options.heliAutoLevel >= 0 ? g_options.heliAutoLevel : vrAircraftHeliAutoLevelKey(), 0, 2)); },
        [] (uint32_t v) { g_options.heliAutoLevel = int32_t(std::min(v, 2u)); });
      add(u8"Veículos", u8"Little Bird / Apache: manche na mão", offOn(),
        [] { return g_options.heliStickFlying >= 0 ? uint32_t(g_options.heliStickFlying) : (vrAircraftHeliStickFlyingKey() ? 1u : 0u); },
        [] (uint32_t v) { g_options.heliStickFlying = v ? 1 : 0; });
      {
        std::vector<std::string> sens;

        for (int32_t p = 50; p <= 200; p += 10)
          sens.push_back(std::to_string(p) + "%");

        add(u8"Veículos", u8"Helicópteros: sensibilidade do manche", sens,
          [] { return uint32_t((std::clamp(int32_t(std::lround(vrAircraftHeliSensitivity() * 100.0f)), 50, 200) - 50) / 10); },
          [] (uint32_t v) { g_options.heliSensitivity = 50 + int32_t(std::min(v, 15u)) * 10; });
      }
      add(u8"Veículos", u8"Helicópteros: inverter o nariz", offOn(),
        [] { return vrAircraftHeliInvertPitch() ? 1u : 0u; }, [] (uint32_t v) { g_options.heliInvertPitch = v ? 1 : 0; });
      // 05/12 C (user: "the SIZE and the POSITION: in the MIDDLE of where I look"): the game's HUD's size and height (the reticle apart)
      {
        static constexpr int32_t HudSizes[] = { 25, 30, 35, 40, 45, 50, 60, 70, 85, 100 };
        static constexpr int32_t HudDrops[] = { 0, 4, 8, 12, 16, 20, 25, 30 };
        std::vector<std::string> sizes, drops;

        for (int32_t s : HudSizes)
          sizes.push_back(str::format(s, " %"));

        for (int32_t d : HudDrops)
          drops.push_back(d == 0 ? std::string(u8"no centro") : str::format(d, u8"° abaixo"));

        add(u8"Veículos", u8"Little Bird / Apache: tamanho do HUD", sizes, [] {
          const int32_t now = g_options.heliHudSize > 0 ? g_options.heliHudSize : vrAircraftHeliHudSizeKey();
          uint32_t best = 0;

          for (uint32_t i = 0; i < std::size(HudSizes); i++)
            if (std::abs(HudSizes[i] - now) < std::abs(HudSizes[best] - now))
              best = i;

          return best;
        }, [] (uint32_t v) { g_options.heliHudSize = HudSizes[std::min<uint32_t>(v, uint32_t(std::size(HudSizes)) - 1)]; });
        add(u8"Veículos", u8"Little Bird / Apache: altura do HUD", drops, [] {
          const int32_t now = g_options.heliHudDrop >= 0 ? g_options.heliHudDrop : vrAircraftHeliHudDropKey();
          uint32_t best = 0;

          for (uint32_t i = 0; i < std::size(HudDrops); i++)
            if (std::abs(HudDrops[i] - now) < std::abs(HudDrops[best] - now))
              best = i;

          return best;
        }, [] (uint32_t v) { g_options.heliHudDrop = HudDrops[std::min<uint32_t>(v, uint32_t(std::size(HudDrops)) - 1)]; });
      }
      // 05/12 guns (user: "impossible to hit the NPCs with the helicopter's machine guns; the cannon's blast bigger"): our own rounds, their cone,
      // their splash, the Apache cannon's blast, the rockets' explosion
      add(u8"Veículos", u8"Helicópteros: tiros calculados (acertar NPCs)", offOn(),
        [] { return (g_options.heliGunSim >= 0 ? g_options.heliGunSim == 1 : vrAircraftHeliGunSimKey()) ? 1u : 0u; },
        [] (uint32_t v) { g_options.heliGunSim = v ? 1 : 0; });
      {
        static constexpr float Spreads[] = { 0.0f, 1.0f, 2.0f, 3.0f, 5.0f, 8.0f, 12.5f };
        static constexpr float Splashes[] = { 0.0f, 0.5f, 0.75f, 1.0f, 1.5f, 2.0f };
        static constexpr float Blasts[] = { 0.0f, 2.0f, 3.0f, 4.0f, 6.0f, 8.0f };
        auto nearest = [] (const float* table, uint32_t count, float now) {
          uint32_t best = 0;

          for (uint32_t i = 0; i < count; i++)
            if (std::abs(table[i] - now) < std::abs(table[best] - now))
              best = i;

          return best;
        };
        (void) nearest;
        add(u8"Veículos", u8"Helicópteros: dispersão das metralhadoras", { u8"nenhuma", u8"1 mrad", u8"2 mrad", u8"3 mrad", u8"5 mrad", u8"8 mrad", u8"12,5 mrad (antes)" },
          [] { return g_options.heliGunSpread >= 0 ? uint32_t(g_options.heliGunSpread) : [] { uint32_t b = 0; for (uint32_t i = 0; i < 7; i++) if (std::abs(Spreads[i] - vrAircraftHeliGunSpreadKey()) < std::abs(Spreads[b] - vrAircraftHeliGunSpreadKey())) b = i; return b; }(); },
          [] (uint32_t v) { g_options.heliGunSpread = int32_t(std::min(v, 6u)); });
        add(u8"Veículos", u8"Helicópteros: estilhaço das metralhadoras", { u8"nenhum", u8"0,5 m", u8"0,75 m", u8"1 m", u8"1,5 m", u8"2 m" },
          [] { return g_options.heliGunSplash >= 0 ? uint32_t(g_options.heliGunSplash) : [] { uint32_t b = 0; for (uint32_t i = 0; i < 6; i++) if (std::abs(Splashes[i] - vrAircraftHeliGunSplashKey()) < std::abs(Splashes[b] - vrAircraftHeliGunSplashKey())) b = i; return b; }(); },
          [] (uint32_t v) { g_options.heliGunSplash = int32_t(std::min(v, 5u)); });
        add(u8"Veículos", u8"Apache: explosão do canhão", { u8"nenhuma", u8"2 m", u8"3 m", u8"4 m", u8"6 m", u8"8 m" },
          [] { return g_options.heliCannonBlast >= 0 ? uint32_t(g_options.heliCannonBlast) : [] { uint32_t b = 0; for (uint32_t i = 0; i < 6; i++) if (std::abs(Blasts[i] - vrAircraftHeliCannonBlastKey()) < std::abs(Blasts[b] - vrAircraftHeliCannonBlastKey())) b = i; return b; }(); },
          [] (uint32_t v) { g_options.heliCannonBlast = int32_t(std::min(v, 5u)); });
      }
      add(u8"Veículos", u8"Helicópteros: explosão dos foguetes", { u8"do jogo (14 m)", u8"do Forefront (5 m)" },
        [] { return (g_options.heliRocketShrink >= 0 ? g_options.heliRocketShrink == 1 : vrAircraftHeliRocketShrinkKey()) ? 1u : 0u; },
        [] (uint32_t v) { g_options.heliRocketShrink = v ? 1 : 0; });
      // 06/12 (user: "o tiro e a morte deles estao atrasados"): the guns' rounds' speed
      add(u8"Veículos", u8"Helicópteros: velocidade das balas", { u8"Forefront (como hoje)", u8"Rápida", u8"Instantânea" },
        [] { return uint32_t(std::clamp(g_options.heliGunSpeed >= 0 ? g_options.heliGunSpeed : vrAircraftHeliGunSpeedKey(), 0, 2)); },
        [] (uint32_t v) { g_options.heliGunSpeed = int32_t(std::min(v, 2u)); });
      // 05/12: the personal VTOL jet (model 14): its stick and throttle in the hands, its stick's sensitivity and inverted nose, the automatic VTOL
      add(u8"Veículos", u8"Jato VTOL: manche e manete na mão", offOn(),
        [] { return g_options.jetStickFlying >= 0 ? uint32_t(g_options.jetStickFlying) : (vrJetStickFlyingKey() ? 1u : 0u); },
        [] (uint32_t v) { g_options.jetStickFlying = v ? 1 : 0; });
      {
        std::vector<std::string> sens;

        for (int32_t p = 50; p <= 200; p += 10)
          sens.push_back(std::to_string(p) + "%");

        add(u8"Veículos", u8"Jato VTOL: sensibilidade do manche", sens,
          [] { return uint32_t((std::clamp(g_options.jetSensitivity >= 0 ? g_options.jetSensitivity : vrJetSensitivityKey(), 50, 200) - 50) / 10); },
          [] (uint32_t v) { g_options.jetSensitivity = 50 + int32_t(std::min(v, 15u)) * 10; });
      }
      add(u8"Veículos", u8"Jato VTOL: inverter o nariz", offOn(),
        [] { return (g_options.jetInvertPitch >= 0 ? g_options.jetInvertPitch == 1 : vrJetInvertPitchKey()) ? 1u : 0u; },
        [] (uint32_t v) { g_options.jetInvertPitch = v ? 1 : 0; });
      add(u8"Veículos", u8"Jato VTOL: VTOL automático", offOn(),
        [] { return (g_options.jetAutoVtol >= 0 ? g_options.jetAutoVtol == 1 : vrJetAutoVtolKey()) ? 1u : 0u; },
        [] (uint32_t v) { g_options.jetAutoVtol = v ? 1 : 0; });
      // 05/12 jet B (user: "the FLYING is not like Forefront's"): its flight arcade (the game's feel) or physical; its HUD, its size and height
      add(u8"Veículos", u8"Jato VTOL: voo", { page(u8"Físico"), page(u8"Arcade (como o jogo)") },
        [] { return (g_options.jetArcade >= 0 ? g_options.jetArcade == 1 : vrJetArcadeKey()) ? 1u : 0u; },
        [] (uint32_t v) { g_options.jetArcade = v ? 1 : 0; });
      add(u8"Veículos", u8"Jato VTOL: HUD", offOn(),
        [] { return (g_options.jetHud >= 0 ? g_options.jetHud == 1 : vrJetHudKey()) ? 1u : 0u; },
        [] (uint32_t v) { g_options.jetHud = v ? 1 : 0; });
      {
        static constexpr int32_t JetHudSizes[] = { 30, 40, 50, 60, 70, 85, 100 };
        static constexpr int32_t JetHudDrops[] = { 0, 4, 8, 12, 16, 20, 25, 30 };
        std::vector<std::string> sizes, drops;

        for (int32_t s : JetHudSizes)
          sizes.push_back(str::format(s, " %"));

        for (int32_t d : JetHudDrops)
          drops.push_back(d == 0 ? std::string(u8"no centro") : str::format(d, u8"° abaixo"));

        add(u8"Veículos", u8"Jato VTOL: tamanho do HUD", sizes, [] {
          const int32_t now = g_options.jetHudSize > 0 ? g_options.jetHudSize : vrJetHudSizeKey();
          uint32_t best = 0;

          for (uint32_t i = 0; i < std::size(JetHudSizes); i++)
            if (std::abs(JetHudSizes[i] - now) < std::abs(JetHudSizes[best] - now))
              best = i;

          return best;
        }, [] (uint32_t v) { g_options.jetHudSize = JetHudSizes[std::min<uint32_t>(v, uint32_t(std::size(JetHudSizes)) - 1)]; });
        add(u8"Veículos", u8"Jato VTOL: altura do HUD", drops, [] {
          const int32_t now = g_options.jetHudDrop >= 0 ? g_options.jetHudDrop : vrJetHudDropKey();
          uint32_t best = 0;

          for (uint32_t i = 0; i < std::size(JetHudDrops); i++)
            if (std::abs(JetHudDrops[i] - now) < std::abs(JetHudDrops[best] - now))
              best = i;

          return best;
        }, [] (uint32_t v) { g_options.jetHudDrop = JetHudDrops[std::min<uint32_t>(v, uint32_t(std::size(JetHudDrops)) - 1)]; });
      }
      // 05/12 B: the personal tanks (their rows always listed; the tanks themselves only with their plugin)
      // 05/12 E: 2 = the right stick turns the view and the turret, the head aims in it; 3 = the stick only
      add(u8"Veículos", u8"Tanques: mira", { page(u8"Cabeça (como o jogo)"), page(u8"Mão direita"), page(u8"Analógico direito + cabeça"), page(u8"Só analógico") },
        [] { return uint32_t(std::clamp(g_options.tankAim >= 0 ? g_options.tankAim : vrOwnTankKey(0), 0, 3)); },
        [] (uint32_t v) { g_options.tankAim = int32_t(std::min(v, 3u)); });
      add(u8"Veículos", u8"Tanques: dirigir", { page(u8"Para onde o analógico aponta (jogo)"), page(u8"Clássico") },
        [] { return uint32_t(std::clamp(g_options.tankStickMode >= 0 ? g_options.tankStickMode : vrOwnTankKey(1), 0, 1)); },
        [] (uint32_t v) { g_options.tankStickMode = int32_t(std::min(v, 1u)); });
      add(u8"Veículos", u8"Tanques: 3ª pessoa ao entrar", offOn(),
        [] { return uint32_t(std::clamp(g_options.tankThird >= 0 ? g_options.tankThird : vrOwnTankKey(2), 0, 1)); },
        [] (uint32_t v) { g_options.tankThird = int32_t(std::min(v, 1u)); });
      add(u8"Veículos", u8"Tanques: trocar de banco", { page(u8"B"), page(u8"Clique do analógico direito"), page(u8"Desligado") },
        [] { return uint32_t(std::clamp(g_options.tankSeatButton >= 0 ? g_options.tankSeatButton : vrOwnTankKey(3), 0, 2)); },
        [] (uint32_t v) { g_options.tankSeatButton = int32_t(std::min(v, 2u)); });
      add(u8"Veículos", u8"Tanques: tripulação morre com o tanque", offOn(),
        [] { return uint32_t(std::clamp(g_options.tankCrewDies >= 0 ? g_options.tankCrewDies : vrOwnTankKey(4), 0, 1)); },
        [] (uint32_t v) { g_options.tankCrewDies = int32_t(std::min(v, 1u)); });
      add(u8"Veículos", u8"Tanques: altura no veículo", { page(u8"Dentro (ombros na escotilha)"), page(u8"Cabeça para fora") },
        [] { return uint32_t(std::clamp(g_options.tankSeatHeight >= 0 ? g_options.tankSeatHeight : vrOwnTankKey(8), 0, 1)); },
        [] (uint32_t v) { g_options.tankSeatHeight = int32_t(std::min(v, 1u)); });
      {
        // 05/12 E: the right stick's speed in the tanks (smooth turning; by steps it turns 30 degrees a push)
        static constexpr int32_t TankStickSpeeds[] = { 30, 45, 60, 90, 120, 180 };
        std::vector<std::string> speeds;

        for (int32_t s : TankStickSpeeds)
          speeds.push_back(str::format(s, u8"°/s"));

        add(u8"Veículos", u8"Tanques: velocidade do analógico", speeds, [] {
          const int32_t now = g_options.tankStickSpeed > 0 ? g_options.tankStickSpeed : vrOwnTankKey(11);
          uint32_t best = 0;

          for (uint32_t i = 0; i < std::size(TankStickSpeeds); i++)
            if (std::abs(TankStickSpeeds[i] - now) < std::abs(TankStickSpeeds[best] - now))
              best = i;

          return best;
        }, [] (uint32_t v) { g_options.tankStickSpeed = TankStickSpeeds[std::min<uint32_t>(v, uint32_t(std::size(TankStickSpeeds)) - 1)]; });
      }
      // 06/12 (user: the right stick turns the tank too)
      add(u8"Veículos", u8"Tanques: analógico direito", { page(u8"Vira o tanque"), page(u8"Vira só a torre"), page(u8"Desligado") },
        [] { return uint32_t(std::clamp(g_options.tankRightStick >= 0 ? g_options.tankRightStick : vrOwnTankKey(12), 0, 2)); },
        [] (uint32_t v) { g_options.tankRightStick = int32_t(std::min(v, 2u)); });
      {
        static constexpr int32_t TankBlastRadii[] = { 8, 10, 12, 15, 20, 25 };
        static constexpr int32_t TankBlastDamages[] = { 300, 450, 600, 800, 1000, 1500 };
        std::vector<std::string> radii, damages;

        for (int32_t r : TankBlastRadii)
          radii.push_back(str::format(r, " m"));

        for (int32_t d : TankBlastDamages)
          damages.push_back(str::format(d));

        add(u8"Veículos", u8"Tanques: raio da explosão", radii, [] {
          const int32_t now = g_options.tankBlastRadius > 0 ? g_options.tankBlastRadius : vrOwnTankKey(13);
          uint32_t best = 0;

          for (uint32_t i = 0; i < std::size(TankBlastRadii); i++)
            if (std::abs(TankBlastRadii[i] - now) < std::abs(TankBlastRadii[best] - now))
              best = i;

          return best;
        }, [] (uint32_t v) { g_options.tankBlastRadius = TankBlastRadii[std::min<uint32_t>(v, uint32_t(std::size(TankBlastRadii)) - 1)]; });
        add(u8"Veículos", u8"Tanques: dano da explosão", damages, [] {
          const int32_t now = g_options.tankBlastDamage > 0 ? g_options.tankBlastDamage : vrOwnTankKey(14);
          uint32_t best = 0;

          for (uint32_t i = 0; i < std::size(TankBlastDamages); i++)
            if (std::abs(TankBlastDamages[i] - now) < std::abs(TankBlastDamages[best] - now))
              best = i;

          return best;
        }, [] (uint32_t v) { g_options.tankBlastDamage = TankBlastDamages[std::min<uint32_t>(v, uint32_t(std::size(TankBlastDamages)) - 1)]; });
      }
      // 05/12 D
      add(u8"Veículos", u8"Tanques: esconder o corpo", offOn(),
        [] { return uint32_t(std::clamp(g_options.tankHideBody >= 0 ? g_options.tankHideBody : vrOwnTankKey(10), 0, 1)); },
        [] (uint32_t v) { g_options.tankHideBody = int32_t(std::min(v, 1u)); });
      add(u8"Veículos", u8"Tanques: atirar", { page(u8"Sempre"), page(u8"Só com o cano na mira") },
        [] { return uint32_t(std::clamp(g_options.tankFireAligned >= 0 ? g_options.tankFireAligned : vrOwnTankKey(9), 0, 1)); },
        [] (uint32_t v) { g_options.tankFireAligned = int32_t(std::min(v, 1u)); });
      add(u8"Veículos", u8"Tanques: HUD", offOn(),
        [] { return uint32_t(std::clamp(g_options.tankHud >= 0 ? g_options.tankHud : vrOwnTankKey(7), 0, 1)); },
        [] (uint32_t v) { g_options.tankHud = int32_t(std::min(v, 1u)); });
      {
        // 06/12: a fine offset around Forefront's own HUD (100 % / 0 degrees = exactly the game's, forefront-ref FASE2-HUD.md)
        static constexpr int32_t TankHudSizes[] = { 80, 90, 100, 110, 120 };
        static constexpr int32_t TankHudDrops[] = { 0, 3, 6, 10, 15 };
        std::vector<std::string> sizes, drops;

        for (int32_t s : TankHudSizes)
          sizes.push_back(str::format(s, " %"));

        for (int32_t d : TankHudDrops)
          drops.push_back(d == 0 ? std::string(u8"no centro") : str::format(d, u8"° abaixo"));

        add(u8"Veículos", u8"Tanques: tamanho do HUD", sizes, [] {
          const int32_t now = g_options.tankHudSize > 0 ? g_options.tankHudSize : vrOwnTankKey(5);
          uint32_t best = 0;

          for (uint32_t i = 0; i < std::size(TankHudSizes); i++)
            if (std::abs(TankHudSizes[i] - now) < std::abs(TankHudSizes[best] - now))
              best = i;

          return best;
        }, [] (uint32_t v) { g_options.tankHudSize = TankHudSizes[std::min<uint32_t>(v, uint32_t(std::size(TankHudSizes)) - 1)]; });
        add(u8"Veículos", u8"Tanques: altura do HUD", drops, [] {
          const int32_t now = g_options.tankHudDrop >= 0 ? g_options.tankHudDrop : vrOwnTankKey(6);
          uint32_t best = 0;

          for (uint32_t i = 0; i < std::size(TankHudDrops); i++)
            if (std::abs(TankHudDrops[i] - now) < std::abs(TankHudDrops[best] - now))
              best = i;

          return best;
        }, [] (uint32_t v) { g_options.tankHudDrop = TankHudDrops[std::min<uint32_t>(v, uint32_t(std::size(TankHudDrops)) - 1)]; });
      }
      add(u8"Veículos", u8"Vertibird: cockpit", { page(u8"Atual"), page(u8"Vigias redondas") },
        [] { return std::min(g_options.vertibirdCockpit, 1u); }, [] (uint32_t v) { g_options.vertibirdCockpit = v; });
      add(u8"Veículos", "Vertibird: voo livre (loop e giro)", offOn(), [] { return g_options.vertibirdFree ? 1u : 0u; }, [] (uint32_t v) { g_options.vertibirdFree = v != 0; });
    }
    // 20/11 (user: "import it so I pick between the two in the game")
    // 20/11 later (user: "remove the old model"): the P-51 itself no longer offered
    add(u8"Veículos", u8"Avião (P-51 Flight): modelo", { page(u8"Stearman (biplano)"), page(u8"Maule"), page(u8"Biplano de guerra"), page(u8"SIAI-Marchetti SF.260"), page(u8"Junkers F13") },
      [] { return g_options.planeModel == 2 ? 1u : g_options.planeModel == 3 ? 2u : g_options.planeModel == 4 ? 3u : g_options.planeModel == 5 ? 4u : 0u; },
      [] (uint32_t v) { g_options.planeModel = v == 4 ? 5u : v == 3 ? 4u : v == 2 ? 3u : v ? 2u : 1u; });
    // 29/11 (user: "import this car like the airplanes, but it is a car"): the Halo Warthog drawn as itself or the Barbie car
    add(u8"Veículos", u8"Warthog: modelo", { page(u8"Warthog (original)"), page(u8"Carro da Barbie (1956)"), page(u8"Buggy") },
      [] { return std::min(g_options.carModel, 2u); }, [] (uint32_t v) { g_options.carModel = std::min(v, 2u); });
    // 21/11 (user): the airplanes' cabin heights and sizes no longer in the menu: his own values fixed (vrOptionsPlaneSize / Lift)
    // 09/11 (user: "first and third person")
    add(u8"Veículos", u8"Paraquedas: visão", { page(u8"1ª pessoa"), page(u8"3ª pessoa") },
      [] { return g_options.parachuteThird ? 1u : 0u; }, [] (uint32_t v) { g_options.parachuteThird = v != 0; });

    // 11/11 (user: "a function for BT like follower NPCs: dismiss him or tell him to stay put"): our own BT (TitanFallout's
    // robot), nobody in it. Each row is the order (either arrow or the value gives it); its value shows whether it is
    // the current one, or why there is none to give
    {
      // 14/11 (online: "my BT disappeared"; the log: 'BT: Dispensar' given from this tab, a row under the Vertibird's, then no
      // BT until the Drop Marker): dismissing asks for a second press within 4 s (its value says so meanwhile;
      // d3d9.vrTitanDismissConfirm)
      auto btRow = [&] (const char* label, uint32_t order) {
        add(u8"Veículos", label, { page(u8"Escolher"), page(u8"Atual"), page(u8"Sem BT perto"), page(u8"Pilotando"), page(u8"Aperte de novo p/ dispensar") },
          [order] {
            if (order == 2 && g_titanDismissConfirm && GetTickCount64() - g_titanDismissArmed < 4000)
              return 4u;

            uint32_t state = vrTitanOrderState();
            return state == 4 ? 3u : state == 3 ? 2u : state == order ? 1u : 0u;
          }, [order] (uint32_t) {
            if (order == 2 && g_titanDismissConfirm) {
              uint64_t now = GetTickCount64();

              if (now - g_titanDismissArmed >= 4000) {
                g_titanDismissArmed = now;
                Logger::info("VR: Titan: 'BT: Dispensar' pressed once: press it again within 4 s to dismiss BT (d3d9.vrTitanDismissConfirm)");
                return;
              }

              g_titanDismissArmed = 0;
              Logger::info("VR: Titan: 'BT: Dispensar' pressed again within 4 s: BT dismissed (the Titan Drop Marker calls another)");
            }

            vrTitanOrder(order);
          });
      };

      btRow(u8"BT: Seguir", 0);
      btRow(u8"BT: Ficar aqui", 1);
      btRow(u8"BT: Dispensar", 2);
      // 13/11 (user: "give our BT the companion command wheel, like the new BT-7274 has"): the game's Companion Commands wheel
      // on our BT, opened once this menu closes and the trigger is let go (vr_titan_wheel.cpp). 14/11 (user: "I want that clicking B
      // near it opens the wheel"): B near BT opens it; this row only with d3d9.vrTitanWheelMenuRow
      if (vrTitanWheelMenuRow())
        add(u8"Veículos", u8"BT: Comandos (roda)", { page(u8"Abrir a roda") }, [] { return 0u; },
          [] (uint32_t) { vrTitanWheelRequest("the VR menu's Veiculos tab"); });
    }

    // 03/12 (user: in vehicles "delayed frames" and sickness, worst in third person fast and turning; vr_ride_comfort.cpp): the four comfort
    // parts approved after the research on VR racing / flight games, each saved in vr_options.ini (then it wins over dxvk.conf's d3d9.vrRide*)
    {
      static constexpr int32_t Radii[] = { 100, 150, 200, 250, 300 };
      auto nearest = [] (const int32_t* list, uint32_t count, int32_t v) {
        uint32_t best = 0;

        for (uint32_t i = 0; i < count; i++)
          if (std::abs(list[i] - v) < std::abs(list[best] - v))
            best = i;

        return best;
      };
      std::vector<std::string> radii, levels;

      for (int32_t r : Radii)
        radii.push_back(str::format(r / 100, ",", (r % 100) / 10, " m"));

      for (int32_t l = 0; l <= 100; l += 10)
        levels.push_back(l == 0 ? page(u8"0% (preso ao veículo)") : l == 100 ? page(u8"100% (sempre nivelado)") : std::to_string(l) + "%");

      // 04/12 (user on d6f0: "improved only a little"): a frame shown again in a vehicle view turned by the camera's turn (vr_openxr_backend)
      // 04/12 d (user on 5dc7: "more improvements in the third-person cameras because of the frames"): new frames on an even slot grid
      add(u8"Conforto no veículo", u8"Ritmo fixo", { page(u8"Desligado"), page(u8"Veículos"), page(u8"Sempre") },
        [] { return uint32_t(std::clamp(vrRideOptionEffective(VrRideOption::Cadence), 0, 2)); },
        [] (uint32_t v) { g_options.rideCadence = int32_t(std::min(v, 2u)); vrRideOptionChanged(VrRideOption::Cadence, g_options.rideCadence); });
      // 04/12 b (cdec: the sign needs the user's A/B): Desligado / Ligado / Invertido (teste)
      // 08/12 (menu0812; user: "Compensar: remova essa porra do menu"; it dragged the car across the picture in third person): the row
      // 'Veículo: compensar quadros repetidos' is gone and the reprojection always off (vr_ride_comfort.cpp vrRideOptionEffective returns 0;
      // vr_options.ini's RideReproject read as 0, d3d9.vrRideReproject ignored). Its code (vrRideReprojectFrame) is kept
      // 04/12 e (user on 73de: "turns need to be smoothed MORE in first AND third person inside the car"; the 1919 log: New Vegas Drivables'
      // first-person seat took the ride's raw turn, 13-65 deg/s rms, peaks 38-153, no vignette): the turn the view takes from the vehicle
      // 04/12 f (user on 812f: "an option BY STEPS, like walking on foot"): + Por passos (the view held, jumped by steps)
      add(u8"Conforto no veículo", u8"1ª pessoa: suavizar o giro", { page(u8"Desligado"), page(u8"Normal"), page(u8"Forte"), page(u8"Máximo"), page(u8"Por passos") },
        [] { return uint32_t(vrRideFirstYawLevel()); },
        [] (uint32_t v) { g_options.rideFirstYaw = int32_t(std::min(v, 4u)); vrRideOptionChanged(VrRideOption::FirstYaw, g_options.rideFirstYaw); });
      {
        // 04/12 g: + 100 % (the tunnel's size now: vr_fsr.cpp)
        static constexpr int32_t FirstVigSteps[] = { 0, 30, 50, 60, 70, 100 };
        add(u8"Conforto no veículo", u8"1ª pessoa: escurecer ao girar", { page(u8"Desligado"), page("30%"), page("50%"), page("60%"), page("70%"), page("100%") },
          [nearest] { return nearest(FirstVigSteps, uint32_t(std::size(FirstVigSteps)), int32_t(std::lround(vrRideFirstVignette(0.6f) * 100.0f))); },
          [] (uint32_t v) { g_options.rideFirstVignette = FirstVigSteps[std::min<uint32_t>(v, 5u)];
                            vrRideOptionChanged(VrRideOption::FirstVignette, g_options.rideFirstVignette); });
      }
      // 04/12 (user on 339d: "the camera is still not good in THIRD PERSON"): the camera's mode and a vignette by its own turning
      // 04/12 f: + Por passos (the camera follows the car's place, its heading jumped behind it by steps)
      // 04/12 g (user on d310: "a reverse logic, another style"): + Sem giro (the heading held in the world), Presa (rigid on a pole)
      add(u8"Conforto no veículo", u8"3ª pessoa: modo da câmera", { page(u8"Antigo (segue o carro)"), page(u8"Suave (rumo da viagem)"), page(u8"Reposiciona (câmera parada)"),
                                                                    page(u8"Por passos"), page(u8"Sem giro (câmera não vira)"), page(u8"Presa (poste atrás do carro)"),
                                                                    page(u8"Presa suave (rumo pela cabeça)") },   // 08/12 (camsuave0812): 6
        [] { return uint32_t(std::clamp(vrRideOptionEffective(VrRideOption::CameraMode), 0, 6)); },
        [] (uint32_t v) { g_options.rideCameraMode = int32_t(std::min(v, 6u)); vrRideOptionChanged(VrRideOption::CameraMode, g_options.rideCameraMode); });
      // 04/12 e (the 1919 log: the chase camera at its 40 deg/s cap in most turns, rms 18-42, 80 past 100 degrees off): its turn smoothing
      add(u8"Conforto no veículo", u8"3ª pessoa: suavizar o giro", { page(u8"Normal"), page(u8"Forte"), page(u8"Máximo") },
        [] { return uint32_t(std::clamp(vrRideOptionEffective(VrRideOption::ChaseYaw), 1, 3) - 1); },
        [] (uint32_t v) { g_options.rideChaseYaw = int32_t(std::min(v, 2u)) + 1; vrRideOptionChanged(VrRideOption::ChaseYaw, g_options.rideChaseYaw); });
      // 04/12 f: the steps of 'Por passos' (1st and 3rd person): the angle (default the on-foot snap turn's) and the blink
      {
        static constexpr int32_t StepAngles[] = { 30, 45, 60 };
        add(u8"Conforto no veículo", u8"Passos: ângulo", { page("30°"), page("45°"), page("60°") },
          [nearest] { return nearest(StepAngles, uint32_t(std::size(StepAngles)), int32_t(std::lround(vrRideStepDegrees()))); },
          [] (uint32_t v) { g_options.rideStepDeg = StepAngles[std::min<uint32_t>(v, 2u)]; vrRideOptionChanged(VrRideOption::StepDeg, g_options.rideStepDeg); });
      }
      add(u8"Conforto no veículo", u8"Passos: piscar", offOn(), [] { return vrRideOptionEffective(VrRideOption::StepBlink) ? 1u : 0u; },
        [] (uint32_t v) { g_options.rideStepBlink = v ? 1 : 0; vrRideOptionChanged(VrRideOption::StepBlink, g_options.rideStepBlink); });
      // 04/12 g (user: "the Hover Bike in FIRST person is almost perfect"): the bikes' and cars' seat jolts absorbed (vr_warthog_diag.cpp)
      add(u8"Conforto no veículo", u8"1ª pessoa: amortecer balanço", offOn(), [] { return vrRideFirstSwayOn() ? 1u : 0u; },
        [] (uint32_t v) { g_options.rideFirstSway = v ? 1 : 0; vrRideOptionChanged(VrRideOption::FirstSway, g_options.rideFirstSway); });
      {
        static constexpr int32_t VigSteps[] = { 0, 30, 50, 70, 100 };   // 04/12 g: + 100 %
        add(u8"Conforto no veículo", u8"3ª pessoa: escurecer ao girar", { page(u8"Desligado"), page("30%"), page("50%"), page("70%"), page("100%") },
          [nearest] { return nearest(VigSteps, uint32_t(std::size(VigSteps)), vrRideOptionEffective(VrRideOption::ChaseVignette)); },
          [] (uint32_t v) { g_options.rideChaseVignette = VigSteps[std::min<uint32_t>(v, 3u)]; vrRideOptionChanged(VrRideOption::ChaseVignette, g_options.rideChaseVignette); });
      }
      add(u8"Conforto no veículo", u8"3ª pessoa: câmera preguiçosa", offOn(), [] { return vrRideOptionEffective(VrRideOption::LazyChase) ? 1u : 0u; },
        [] (uint32_t v) { g_options.rideLazyChase = v ? 1 : 0; vrRideOptionChanged(VrRideOption::LazyChase, g_options.rideLazyChase); });
      add(u8"Conforto no veículo", u8"3ª pessoa: folga da câmera", radii,
        [nearest] { return nearest(Radii, uint32_t(std::size(Radii)), vrRideOptionEffective(VrRideOption::LazyRadius)); },
        [] (uint32_t v) { g_options.rideLazyRadius = Radii[std::min<uint32_t>(v, uint32_t(std::size(Radii)) - 1)];
                          vrRideOptionChanged(VrRideOption::LazyRadius, g_options.rideLazyRadius); });
      items.back().noWrap = true;
      add(u8"Conforto no veículo", u8"Horizonte nivelado: carros e motos", levels,
        [] { return uint32_t(std::clamp((vrRideOptionEffective(VrRideOption::HorizonGround) + 5) / 10, 0, 10)); },
        [] (uint32_t v) { g_options.rideHorizonGround = int32_t(std::min(v, 10u)) * 10; vrRideOptionChanged(VrRideOption::HorizonGround, g_options.rideHorizonGround); });
      items.back().noWrap = true;
      // 04/12 c (user on 144f: "in MY planes, turning, the HEAD rotates and LEAVES the body"; the 144f log: RideHorizonAir=100 in
      // vr_options.ini, 'horizon over 5 s (aircraft cockpit, aircraft; 100 % level)': the aircraft rolled up to 180 degrees, 0 reached the
      // view, while the pilot's body, arms and cockpit are posed in the aircraft's rolling frame): the aircraft row is gone and the level
      // is never applied in an aircraft (vrRideHorizon)
      // 04/12 e (user on fdd8 / 73de: the rest frame "doesn't help at all": REJECTED): its row '3a pessoa: moldura fixa' out of the menu
      // (d3d9.vrRideRestFrame still 0 = off by default; vr_options.ini's RideRestFrame still read)
      add(u8"Conforto no veículo", u8"Desempenho no veículo", { page(u8"Desligado"), page(u8"Leve"), page(u8"M\u00E9dio"), page(u8"Forte") },
        [] { return uint32_t(std::clamp(vrRideOptionEffective(VrRideOption::Perf), 0, 3)); },
        [] (uint32_t v) { g_options.ridePerf = int32_t(std::min(v, 3u)); vrRideOptionChanged(VrRideOption::Perf, g_options.ridePerf); });
      // 06/12 round 19 (perf-0512): the aircraft's object reach beyond 'Forte', adaptive by default
      add(u8"Conforto no veículo", u8"Aeronaves: alcance dos objetos", { page(u8"Automático"), page(u8"Forte (como hoje)"), page(u8"Muito forte") },
        [] { return uint32_t(std::clamp(g_options.aircraftReach, 0, 2)); },
        [] (uint32_t v) { g_options.aircraftReach = int32_t(std::min(v, 2u)); notifyChanged(); });
    }

    // 09/11 (user, co-op: "we can't talk in the game")
    // 11/11 (user: "fix the menu, the online's settings, take the IP stuff out"): the online's options all in its tab
    add("Online", u8"Tela de salas", { page(u8"Abrir (aponte e gatilho)") }, [] { return 0u; },
      [] (uint32_t) { vrNetLobbyScreenRequest("the VR menu's Online tab"); });
    // 15/11 (PvP stage 1): the PvP screen, separate from the co-op rooms (browser, create, lobby; in a match its controls)
    add("Online", u8"PvP", { page(u8"Abrir (aponte e gatilho)") }, [] { return 0u; },
        [] (uint32_t) { vrNetPvpScreenRequest("the VR menu's Online tab"); });
    add("Online", u8"Voz no co-op", { page(u8"Desligada"), page(u8"Ligada") },
      [] { return g_options.coopVoice ? 1u : 0u; }, [] (uint32_t v) { g_options.coopVoice = v != 0; });
    // 12/11 tidy: the crash-bisect rows (VR body and hands, NPC physics) are gone; both parts are always on (vr_options_file.cpp)
    // 10/11 (user: "hold my friend too, pull him"; being moved by another in VR sickens some)
    // 11/11 (user: "rooms without Steam like MODWVR's, keeping by IP and by Steam"): the co-op's Host/Join stay; here the rooms
    // found (DHT + LAN), picking one sets the co-op's JoinAddress
    // 11/11 (user: "take that IP stuff out"): the rooms by address, my IP and the Join Co-op hint gone; the rooms' screen
    // (Tela de salas, above) lists the rooms and joins them

    add("Online", u8"Amigo pode me puxar", { page(u8"Não"), page(u8"Sim") },
      [] { return g_options.netLetPull ? 1u : 0u; }, [] (uint32_t v) { g_options.netLetPull = v != 0; });
    add("Online", u8"Microfone: sensibilidade", { page(u8"Alta"), page(u8"Média"), page(u8"Baixa") },
      [] { return std::min(g_options.voiceGate, 2u); }, [] (uint32_t v) { g_options.voiceGate = std::min(v, 2u); });
    // 12/11 (co-op, the audit fnvvr16: New Vegas Co-op's names drawn on the flat HUD): FNVVR's own over his head, in VR
    add("Online", u8"Nome em cima do outro", { page(u8"Desligado"), page(u8"Ligado") },
      [] { return g_options.netNameTags ? 1u : 0u; }, [] (uint32_t v) { g_options.netNameTags = v != 0; });
    // 12/11 (co-op: a text chat in VR, "paste text typed on the PC"): quick phrases, a keyboard, the PC's clipboard (vr_net_chat.cpp)
    add("Online", u8"Chat de texto", { page(u8"Abrir") }, [] { return 0u; },
      [] (uint32_t) { vrNetChatRequest("the VR menu's Online tab"); });
    // 12/11 (user: a host / session panel like MODWVR's): the co-op session's players, ping, go to, kick, mic, end the room
    // (vr_host_panel.cpp); the row is listed only while in a co-op session (the menu's items are built each time it opens)
    if (vrHostPanelAvailable()) {
      add("Online", u8"Sala: jogadores e controles", { page(u8"Abrir painel") }, [] { return 0u; },
        [] (uint32_t) { vrHostPanelRequest("the VR menu's Online tab"); });
      // 13/11 (user, co-op: give items to the friend): the room panel opened on its give page (vr_net_give.cpp); in the
      // world, an item held and let go of at his hand is given too
      add("Online", u8"Dar item", { page(u8"Abrir") }, [] { return 0u; },
        [] (uint32_t) { vrHostPanelRequestGive("the VR menu's Online tab (Dar item)"); });
    }

    // 09/11 (user: "put the test one back in the menu"): on or off here, from the game's next start (it takes the place of the online's other player)
    add("Testes", u8"Piloto de teste (reiniciar o jogo)", offOn(), [] { return g_options.testPilot ? 1u : 0u; }, [] (uint32_t v) { g_options.testPilot = v != 0; });

    // 24/11 (user: a first single-pass test, A/B in the same session): the world's culling once a frame for both eyes, live, not saved
    // (d3d9.vrSinglePass sets it at the start; a line 'VR: Single pass' every 5 s)
    add("Testes", u8"Passe único (teste de FPS)", offOn(), [] { return vrSinglePassOn() ? 1u : 0u; },
      [] (uint32_t v) { vrSinglePassSet(v != 0, "the VR menu's Tests tab"); });

    // 09/11 (user: an NPC flying another Vertibird, told to take off and to land): while he is on
    if (vrNetBotEnabled())
      add("Testes", u8"Piloto de teste (NPC)", { page(u8"Sozinho, quando você decolar"), page(u8"Decolar e voar"), page(u8"Pousar e descer"), page(u8"Duelo") }, [] { return g_netBotMode; }, [] (uint32_t v) { g_netBotMode = v; });

    // 08/12 (menu0812; the tabs by theme): the rows in MenuTabs' order, each tab's in MenuLayout's, the rest in add() order
    {
      std::vector<uint32_t> perm(items.size());

      for (uint32_t i = 0; i < uint32_t(perm.size()); i++)
        perm[i] = i;

      std::stable_sort(perm.begin(), perm.end(), [&] (uint32_t a, uint32_t b) {
        const Order& x = order[a];
        const Order& y = order[b];

        if (x.tab != y.tab)
          return x.tab < y.tab;

        if (x.rank != y.rank)
          return x.rank < y.rank;

        return x.index < y.index;
      });

      std::vector<VrMenuItem> sorted;
      sorted.reserve(items.size());

      for (uint32_t i : perm)
        sorted.push_back(std::move(items[i]));

      items = std::move(sorted);

      static bool said = false;

      if (!said) {
        said = true;
        Logger::info(str::format("VR: Menu: 08/12 tabs by theme (vr_options_menu.cpp MenuLayout): ", placedByLabel, " rows placed by name, ",
          "the 'Armas no corpo' and helicopter / jet / tank rows by their tab; other rows without a place in MenuLayout (shown at the end of their tab): ",
          placedByTab.empty() ? std::string("none") : placedByTab));
      }
    }

    // 06/12 (the menu slimmed): the rows of this menu (the simple or the complete one); removed rows never enter
    {
      size_t shown = 0, hiddenRows = 0, removedRows = 0;
      std::vector<VrMenuItem> kept;
      kept.reserve(items.size());
      std::vector<std::pair<std::string, size_t>> perTab;

      for (VrMenuItem& item : items) {
        if (item.level >= 2) {
          removedRows++;
          continue;
        }

        if (item.level == 1)
          hiddenRows++;

        if (item.level == 1 && !g_options.menuFull)
          continue;

        shown++;
        auto at = std::find_if(perTab.begin(), perTab.end(), [&] (const auto& p) { return p.first == item.tab; });

        if (at == perTab.end())
          perTab.push_back({ item.tab, 1 });
        else
          at->second++;

        kept.push_back(std::move(item));
      }

      items = std::move(kept);

      if (g_menuLoggedMode != int(g_options.menuFull)) {
        g_menuLoggedMode = int(g_options.menuFull);
        std::string tabs;

        for (const auto& p : perTab)
          tabs += str::format(tabs.empty() ? "" : ", ", p.first, " ", p.second);

        Logger::info(str::format("VR: Menu: ", g_options.menuFull ? "completo" : "simples", ": ", shown, " rows shown, ", hiddenRows,
          " hidden (completo shows them), ", removedRows, " removed from the menu (dev rows: d3d9.vrMenuDevRows); dev rows ", g_menuDevRows ? "on" : "off",
          "; per tab: ", tabs));
      }
    }

    // 12/11: once, how many rows and tabs the menu has
    {
      static bool logged = false;

      if (!logged) {
        logged = true;
        std::vector<std::string> tabs;
        std::string perTab;

        for (const VrMenuItem& item : items) {
          size_t index = 0;

          while (index < tabs.size() && tabs[index] != item.tab)
            index++;

          if (index == tabs.size())
            tabs.push_back(item.tab);
        }

        for (const std::string& tab : tabs) {
          size_t count = 0;

          for (const VrMenuItem& item : items)
            if (item.tab == tab)
              count++;

          perTab += str::format(perTab.empty() ? "" : ", ", tab, " ", count);
        }

        // 19/11: what the panel cannot show (vr_quick_menu.cpp: 9 rows a tab, 3 rows of 5 tabs)
        std::string hidden;

        for (const std::string& tab : tabs) {
          size_t count = 0;

          for (const VrMenuItem& item : items)
            if (item.tab == tab)
              count++;

          if (count > 9)
            hidden += str::format(hidden.empty() ? "" : ", ", tab, " has ", count, " rows (scrolled, 9 at a time)");
        }

        if (tabs.size() > 15)
          hidden += str::format(hidden.empty() ? "" : ", ", tabs.size(), " tabs (", tabs.size() - 15, " not shown)");

        Logger::info(hidden.empty() ? std::string("VR: The VR menu: every row and every tab fits the panel (9 rows a tab, 15 tabs)")
                                    : std::string("VR: The VR menu: ") + hidden);
        Logger::info(str::format("VR: The VR menu: ", items.size(), " options in ", tabs.size(), " tabs (08/12 menu0812: the tabs by theme, ",
          "MenuLayout; the row 'Veiculo: compensar quadros repetidos' removed; ", perTab, ")"));
      }
    }

    return items;
  }

}
