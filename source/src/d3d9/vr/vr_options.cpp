#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>

#include "vr_options.h"

namespace dxvk {

  namespace {

    constexpr char SmoothTurnName[]      = "smoothturn";
    constexpr char SmoothTurnSpeedName[] = "smoothturnspeed";
    constexpr char PipBoyScaleName[]     = "pipboyscale";
    constexpr char ManualReloadName[]    = "manualreload";
    constexpr char MeleeTiltName[]       = "meleetilt";
    constexpr char PhysicalSneakName[]   = "physicalsneak";
    constexpr char SeatedName[]          = "seated";
    constexpr char ScopeTintName[]       = "scopetint";
    constexpr char ScopeMarkName[]       = "scopemark";
    constexpr char NightVisionModeName[] = "nightvisionmode";
    constexpr char BinocularMarkName[]   = "binocularmark";
    constexpr char FsrSharpnessName[]    = "fsrsharpness";
    constexpr char RenderScaleName[]     = "renderscale";
    constexpr char MeleeDamageName[]     = "meleedamage";
    constexpr char VertibirdCabinName[]  = "vertibirdcabin";
    constexpr char VertibirdFreeName[]   = "vertibirdfree";
    constexpr char VertibirdModelName[]  = "vertibirdmodel";
    constexpr char PlaneModelName[]      = "planemodel";
    constexpr char CarModelName[]        = "carmodel";
    constexpr char PlaneLiftSName[]      = "planeliftstearman";
    constexpr char PlaneLiftMName[]      = "planeliftmaule";
    constexpr char PlaneSizeSName[]      = "planesizestearman";
    constexpr char PlaneSizeMName[]      = "planesizemaule";
    constexpr char VertibirdCockpitName[] = "vertibirdcockpit";
    constexpr char LanguageName[]        = "language";
    constexpr char FsrContrastName[]     = "fsrcontrast";
    constexpr char ColourCoolName[]      = "colourcool";
    constexpr char FogLevelName[]        = "foglevel";
    constexpr char ColourSaturationName[] = "coloursaturation";
    constexpr char BodyBehindName[]      = "bodybehind";
    constexpr char ViewAboveName[]       = "viewabove";
    constexpr char SeatedDepthName[]     = "seateddepth";
    constexpr char LivePipBoyName[]      = "livepipboy";
    constexpr char PipBoyInFrontName[]   = "pipboyinfront";
    constexpr char PipBoyWristName[]     = "pipboywrist";
    constexpr char PipBoyGlassName[]     = "pipboyglass";
    constexpr char PipBoyHandInputName[] = "pipboyhandinput";
    constexpr char PipBoyListRefreshName[] = "pipboylistrefresh";
    constexpr char PipBoyAlwaysOnName[]  = "pipboyalwayson";
    constexpr char ParachuteThirdName[]  = "parachutethird";
    constexpr char BloodOnScreenName[]   = "bloodonscreen";
    constexpr char ModwvrBloodName[]     = "modwvrblood";
    constexpr char BloodDropsName[]      = "blooddrops";
    constexpr char ScopeSteadyName[]     = "scopesteady";
    constexpr char HeldSteadyName[]      = "heldsteady";
    constexpr char FlashlightName[]      = "flashlight";
    constexpr char FlashlightPowerName[] = "flashlightpower";
    constexpr char FlashlightReachName[] = "flashlightreach";
    constexpr char FlashlightBeamName[]  = "flashlightbeam";
    constexpr char WeaponSwapName[]      = "weaponswap";
    constexpr char GunBashName[]         = "gunbash";
    constexpr char GunParryName[]        = "gunparry";
    constexpr char LieModeName[]         = "liemode";
    constexpr char LieEyeHeightName[]    = "lieeyeheight";
    constexpr char LieEyeAheadName[]     = "lieeyeahead";
    constexpr char LieLegSpeedName[]     = "lielegspeed";
    constexpr char LieLegSideName[]      = "lielegside";
    constexpr char TestPilotName[]       = "testpilot";
    constexpr char CoopVoiceName[]       = "coopvoice";
    constexpr char NetPoseName[]         = "netpose";
    constexpr char NetNpcPhysicsName[]   = "netnpcphysics";
    constexpr char NetLetPullName[]      = "netletpull";
    constexpr char NetNameTagsName[]     = "netnametags";
    constexpr char VoiceGateName[]       = "voicegate";
    constexpr char GripEditName[]        = "gripedit";
    constexpr char MeleeGripEditName[]   = "meleegripedit";
    constexpr char VatsCameraName[]      = "vatscamera";
    constexpr char HoldEditName[]        = "holdedit";
    constexpr char ProfileName[]         = "profile";

    std::string trim(const std::string& text) {
      size_t begin = 0;
      size_t end   = text.size();

      while (begin < end && std::isspace(static_cast<unsigned char>(text[begin])))
        begin++;

      while (end > begin && std::isspace(static_cast<unsigned char>(text[end - 1])))
        end--;

      return text.substr(begin, end - begin);
    }


    std::string lower(std::string text) {
      std::transform(text.begin(), text.end(), text.begin(),
        [] (unsigned char c) { return char(std::tolower(c)); });
      return text;
    }


    bool parseBool(const std::string& text, bool& value) {
      if (text.empty())
        return false;

      // 05/12: seven switches are saved as the words true/false (VertibirdFree, Fsr3SoftAlpha, Fsr3CleanDots, Fsr3HandMotion,
      // Fsr3Sharpen, Fsr3Jitter, Fsr3ResetOnJump) and only numbers were read back, so they returned to their defaults at
      // every start of the game (proven 05/12: Fsr3SoftAlpha=false in the file, soft foliage on in the log). The words are read too.
      const std::string word = lower(text);
      if (word == "true")  { value = true;  return true; }
      if (word == "false") { value = false; return true; }

      char* end = nullptr;
      long number = std::strtol(text.c_str(), &end, 10);

      if (*end)
        return false;

      value = number != 0;
      return true;
    }


    // Reads a positive number, brought into [low, high]
    bool parseFloat(const std::string& text, float low, float high, float& value) {
      if (text.empty())
        return false;

      char* end = nullptr;
      double number = std::strtod(text.c_str(), &end);

      // 05/12: 0 is read when the caller allows it (low <= 0). Nineteen switches saved as 0 (FsrSharpness, FsrContrast, SharpenMode,
      // CasStrength, ColourCool, ColourSaturation, BodyBehind, ViewAbove, Language, WeaponSwap, FogLevel, ScopeMark ...) were refused here
      // and returned to their defaults at every start (proven 05/12: "Nitidez FSR" left at Desligado, the next session started with 1).
      if (*end || !(number > 0.0 || (number == 0.0 && low <= 0.0f)))
        return false;

      value = std::min(std::max(float(number), low), high);
      return true;
    }


    // Position of a value on evenly spaced steps from min, the closest one
    uint32_t closestStep(float value, float min, float step, uint32_t count) {
      float position = (value - min) / step + 0.5f;

      if (!(position > 0.0f))
        return 0;

      return std::min(uint32_t(position), count - 1);
    }


    // 28/10: a position on steps, 0 included
    void parseStep(const std::string& text, uint32_t count, uint32_t& value) {
      char* end = nullptr;
      long number = std::strtol(text.c_str(), &end, 10);

      if (!text.empty() && !*end && number >= 0)
        value = std::min(uint32_t(number), count - 1);
    }


    // 28/10: a length in metres, 0 included
    void parseMetres(const std::string& text, float& value) {
      char* end = nullptr;
      double number = std::strtod(text.c_str(), &end);

      if (!text.empty() && !*end && number >= 0.0 && number < 4.0)
        value = float(number);
    }


    // 28/10: "p<n><field>" of the n-th player (1 to VrProfileCount), its field
    bool profileField(const std::string& name, uint32_t& index, std::string& field) {
      if (name.size() < 3 || name[0] != 'p' || name[1] < '1' || name[1] > char('0' + VrProfileCount))
        return false;

      index = uint32_t(name[1] - '1');
      field = name.substr(2);
      return true;
    }


    std::string formatFloat(float value) {
      char text[32];
      std::snprintf(text, sizeof(text), "%g", value);
      return text;
    }

  }


  uint32_t vrSmoothTurnSpeedToStep(float speed) {
    return closestStep(speed, VrSmoothTurnSpeedMin, VrSmoothTurnSpeedStep, VrSmoothTurnSpeedSteps);
  }


  float vrSmoothTurnStepToSpeed(uint32_t step) {
    return VrSmoothTurnSpeedMin + float(std::min(step, VrSmoothTurnSpeedSteps - 1)) * VrSmoothTurnSpeedStep;
  }


  uint32_t vrPipBoyScaleToStep(float scale) {
    return closestStep(scale, VrPipBoyScaleMin, VrPipBoyScaleStep, VrPipBoyScaleSteps);
  }


  float vrPipBoyStepToScale(uint32_t step) {
    return VrPipBoyScaleMin + float(std::min(step, VrPipBoyScaleSteps - 1)) * VrPipBoyScaleStep;
  }


  void vrParseOptions(const std::string& text, VrOptions& options) {
    size_t position = 0;
    // 19/11: an old file (Upscaler / TemporalQuality / FsrSharpness, no Fsr3Quality) carried over to FSR 3.1
    bool fsr3Seen = false, fsr3SharpSeen = false, oldQuality = false, oldSharp = false, areaSeen = false;

    while (position <= text.size()) {
      size_t lineEnd = text.find('\n', position);

      if (lineEnd == std::string::npos)
        lineEnd = text.size();

      std::string line = trim(text.substr(position, lineEnd - position));
      position = lineEnd + 1;

      if (line.empty() || line[0] == ';' || line[0] == '#' || line[0] == '[')
        continue;

      size_t separator = line.find('=');

      if (separator == std::string::npos)
        continue;

      std::string name  = lower(trim(line.substr(0, separator)));
      std::string value = trim(line.substr(separator + 1));

      if (name == SmoothTurnName)
        parseBool(value, options.smoothTurn);
      else if (name == SmoothTurnSpeedName)
        parseFloat(value, VrSmoothTurnSpeedMin, vrSmoothTurnStepToSpeed(VrSmoothTurnSpeedSteps - 1), options.smoothTurnSpeed);
      else if (name == PipBoyScaleName)
        parseFloat(value, VrPipBoyScaleMin, vrPipBoyStepToScale(VrPipBoyScaleSteps - 1), options.pipBoyScale);
      else if (name == ManualReloadName)
        parseBool(value, options.manualReload);
      else if (name == MeleeTiltName) {
        float step = float(options.meleeTilt);
        parseFloat(value, 0.0f, float(VrMeleeTiltSteps - 1), step);
        options.meleeTilt = uint32_t(std::lround(step));
      }
      else if (name == PhysicalSneakName)
        parseBool(value, options.physicalSneak);
      else if (name == SeatedName)
        parseBool(value, options.seated);
      else if (name == ScopeTintName) {
        float tint = float(options.scopeTint);
        parseFloat(value, 0.0f, float(VrScopeTintCount - 1), tint);
        options.scopeTint = uint32_t(std::lround(tint));
      }
      else if (name == ScopeMarkName) {
        float mark = float(options.scopeMark);
        parseFloat(value, 0.0f, float(VrScopeMarkCount - 1), mark);
        options.scopeMark = uint32_t(std::lround(mark));
      }
      else if (name == NightVisionModeName) {
        float mode = float(options.nightVisionMode);
        parseFloat(value, 0.0f, float(VrNightVisionModeCount - 1), mode);
        options.nightVisionMode = uint32_t(std::lround(mode));
      }
      else if (name == BinocularMarkName) {
        float mark = float(options.binocularMark);
        parseFloat(value, 0.0f, float(VrScopeMarkCount - 1), mark);
        options.binocularMark = uint32_t(std::lround(mark));
      }
      else if (name == LanguageName) {
        float choice = float(options.language);
        parseFloat(value, 0.0f, 2.0f, choice);
        options.language = uint32_t(std::lround(choice));
      }
      else if (name == MeleeDamageName) {
        float percent = float(options.meleeDamage);
        parseFloat(value, 10.0f, 200.0f, percent);
        options.meleeDamage = uint32_t(std::lround(percent));
      }
      else if (name == VertibirdFreeName) {
        parseBool(value, options.vertibirdFree);
      }
      else if (name == VertibirdModelName) {
        options.vertibirdModel = std::min<uint32_t>(uint32_t(std::atoi(value.c_str())), 14u);   // 05/12: 12/13 personal, 14 the jet
      }
      else if (name == CarModelName) {
        options.carModel = std::min<uint32_t>(uint32_t(std::atoi(value.c_str())), 2u);   // 30/11: 2 = the buggy
      }
      else if (name == PlaneModelName) {
        options.planeModel = std::min<uint32_t>(uint32_t(std::atoi(value.c_str())), 5u);
      }
      else if (name == PlaneLiftSName) {
        options.planeLiftStearman = std::clamp(std::atoi(value.c_str()), -30, 40);
      }
      else if (name == PlaneLiftMName) {
        options.planeLiftMaule = std::clamp(std::atoi(value.c_str()), -30, 40);
      }
      else if (name == PlaneSizeSName) {
        options.planeSizeStearman = std::clamp(std::atoi(value.c_str()), 80, 160);
      }
      else if (name == PlaneSizeMName) {
        options.planeSizeMaule = std::clamp(std::atoi(value.c_str()), 80, 160);
      }
      else if (name == VertibirdCockpitName) {
        options.vertibirdCockpit = std::min<uint32_t>(uint32_t(std::atoi(value.c_str())), 1u);
      }
      else if (name == VertibirdCabinName) {
        float percent = float(options.vertibirdCabin);
        parseFloat(value, 25.0f, 100.0f, percent);
        options.vertibirdCabin = uint32_t(std::lround(percent));
      }
      else if (name == RenderScaleName) {
        float percent = float(options.renderScale);
        parseFloat(value, 0.0f, 150.0f, percent);
        options.renderScale = uint32_t(std::lround(percent));
      }
      else if (name == FsrSharpnessName && (oldSharp = true)) {
        float step = float(options.fsrSharpness);
        parseFloat(value, 0.0f, float(VrFsrSharpnessSteps - 1), step);
        options.fsrSharpness = uint32_t(std::lround(step));
      }
      else if (name == ViewAboveName) {
        float step = float(options.viewAbove);
        parseFloat(value, 0.0f, float(VrViewAboveSteps - 1), step);
        options.viewAbove = uint32_t(std::lround(step));
      }
      else if (name == BodyBehindName) {
        float step = float(options.bodyBehind);
        parseFloat(value, 0.0f, float(VrBodyBehindSteps - 1), step);
        options.bodyBehind = uint32_t(std::lround(step));
      }
      else if (name == FogLevelName) {
        float step = float(options.fogLevel);
        parseFloat(value, 0.0f, float(VrFogSteps - 1), step);
        options.fogLevel = uint32_t(std::lround(step));
      }
      else if (name == ColourCoolName) {
        float step = float(options.colourCool);
        parseFloat(value, 0.0f, float(VrColourCoolSteps - 1), step);
        options.colourCool = uint32_t(std::lround(step));
      }
      else if (name == ColourSaturationName) {
        float step = float(options.colourSaturation);
        parseFloat(value, 0.0f, float(VrColourSaturationSteps - 1), step);
        options.colourSaturation = uint32_t(std::lround(step));
      }
      else if (name == "sharpenmode") {
        float step = float(options.sharpenMode);
        parseFloat(value, 0.0f, float(VrSharpenModeCount - 1), step);
        options.sharpenMode = uint32_t(std::lround(step));
      }
      else if (name == "fsr3extracas")
        parseStep(value, VrFsr3ExtraCasSteps, options.fsr3ExtraCas);
      else if (name == "fsr3softalpha")
        parseBool(value, options.fsr3SoftAlpha);
      else if (name == "fsr3handmotion")
        parseBool(value, options.fsr3HandMotion);
      else if (name == "fsr3transparency")
        parseStep(value, VrFsr3TransparencySteps, options.fsr3Transparency);
      else if (name == "fsr3msaa")
        parseStep(value, VrFsr3MsaaSteps, options.fsr3Msaa);
      else if (name == "antialiasing")
        parseStep(value, VrAntiAliasingSteps, options.antiAliasing);
      else if (name == "fsr3cleandots")
        parseBool(value, options.fsr3CleanDots);
      else if (name == "fsr3area")
        areaSeen = true, options.fsr3AreaSet = true, parseStep(value, VrFsr3AreaSteps, options.fsr3Area);
      else if (name == "fsr3quality")
        fsr3Seen = true, parseStep(value, VrFsr3QualitySteps, options.fsr3Quality);
      else if (name == "fsr3sharpen")
        parseBool(value, options.fsr3SharpenOn);
      else if (name == "fsr3sharpness")
        fsr3SharpSeen = true, parseStep(value, VrFsr3SharpnessSteps, options.fsr3Sharpness);
      else if (name == "fsr3mipbias")
        parseStep(value, VrFsr3MipBiasSteps, options.fsr3MipBias);
      else if (name == "fsr3reactive")
        parseStep(value, VrFsr3ReactiveSteps, options.fsr3Reactive);
      else if (name == "fsr3near")
        parseStep(value, VrFsr3NearSteps, options.fsr3Near);
      else if (name == "fsr3jitter")
        parseBool(value, options.fsr3Jitter);
      else if (name == "fsr3velocity")
        parseStep(value, VrFsr3VelocitySteps, options.fsr3Velocity);
      else if (name == "fsr3resetonjump")
        parseBool(value, options.fsr3ResetOnJump);
      else if (name == "upscaler") {
        float step = float(options.upscaler);
        parseFloat(value, 0.0f, 2.0f, step);
        options.upscaler = uint32_t(std::lround(step));
      }
      else if (name == "temporalquality" && (oldQuality = true)) {
        float step = float(options.temporalQuality);
        parseFloat(value, 0.0f, float(VrTemporalQualitySteps - 1), step);
        options.temporalQuality = uint32_t(std::lround(step));
      }
      else if (name == "casstrength") {
        float step = float(options.casStrength);
        parseFloat(value, 0.0f, float(VrCasStrengthSteps - 1), step);
        options.casStrength = uint32_t(std::lround(step));
      }
      else if (name == FsrContrastName) {
        float step = float(options.fsrContrast);
        parseFloat(value, 0.0f, float(VrFsrContrastSteps - 1), step);
        options.fsrContrast = uint32_t(std::lround(step));
      }
      else if (name == SeatedDepthName)
        parseStep(value, VrSeatedDepthSteps, options.seatedDepth);
      else if (name == LivePipBoyName)
        parseBool(value, options.livePipBoy);
      else if (name == PipBoyInFrontName)
        parseBool(value, options.pipBoyInFront);
      else if (name == PipBoyWristName)
        parseBool(value, options.pipBoyWrist);
      else if (name == PipBoyGlassName)
        parseBool(value, options.pipBoyGlass);
      else if (name == PipBoyHandInputName)
        parseBool(value, options.pipBoyHandInput);
      // 05/12: the menus' stick lock (-1 = not chosen)
      else if (name == "menusticklock") {
        char* end = nullptr;
        long number = std::strtol(value.c_str(), &end, 10);

        if (!value.empty() && !*end)
          options.menuStickLock = number < 0 ? -1 : int32_t(std::min(number, 2L));
      }
      // 06/12: the power armour's weight rows (-1 = not chosen; vrPowerArmorWeight)
      // 06/12: the power armour's dashboard
      else if (name == "powerarmordash") {
        char* end = nullptr;
        long number = std::strtol(value.c_str(), &end, 10);

        if (!value.empty() && !*end)
          options.paDash = number < 0 ? -1 : int32_t(std::min(number, 1L));
      }
      else if (name == "powerarmordashheight")
        parseStep(value, 5u, options.paDashHeight);
      else if (name == "powerarmordashsize")
        parseStep(value, 5u, options.paDashSize);
      // 06/12: the power armour helmet's inside (-1 = not chosen)
      else if (name.rfind("pahelmet", 0) == 0) {
        static const char* const Names[7] = { "pahelmet", "pahelmetglass", "pahelmetsize", "pahelmetforward", "pahelmetup", "pahelmetlimits", "pahelmetinertia" };
        char* end = nullptr;
        long number = std::strtol(value.c_str(), &end, 10);

        for (uint32_t i = 0; i < 7; i++) {
          if (name == Names[i] && !value.empty() && !*end)
            options.paHelmet[i] = number < 0 ? -1 : int32_t(std::min(number, i >= 2 && i <= 4 ? 4L : 1L));
        }

        // 06/12: its model
        if (name == "pahelmetmodel" && !value.empty() && !*end)
          options.paHelmetModel = number < 0 ? -1 : int32_t(std::min(number, 7L));
      }
      else if (name == "powerarmornofall" || name == "powerarmorimpact" || name == "powerarmorsteps") {
        char* end = nullptr;
        long number = std::strtol(value.c_str(), &end, 10);

        if (!value.empty() && !*end) {
          int32_t v = number < 0 ? -1 : int32_t(std::min(number, 1L));
          (name == "powerarmornofall" ? options.paNoFall : name == "powerarmorimpact" ? options.paImpact : options.paSteps) = v;
        }
      }
      // 05/12: the two-wheelers' turn assist (-1 = not chosen)
      else if (name == "biketurnassist") {
        char* end = nullptr;
        long number = std::strtol(value.c_str(), &end, 10);

        if (!value.empty() && !*end)
          options.bikeTurnAssist = number < 0 ? -1 : int32_t(std::min(number, 2L));
      }
      // 05/12 night (perf-0512): the Settings > VR rows (-1 = not chosen)
      else if (name == "framegen") {   // 06/12 (the Frame Gen row saved)
        char* end = nullptr;
        long number = std::strtol(value.c_str(), &end, 10);

        if (!value.empty() && !*end)
          options.frameGen = number < 0 ? -1 : int32_t(std::min(number, 1L));
      }
      else if (name == "fovrender") {
        char* end = nullptr;
        long number = std::strtol(value.c_str(), &end, 10);

        if (!value.empty() && !*end)
          options.fovRender = number < 0 ? -1 : int32_t(std::min(number, 100L));
      }
      else if (name == "cameratracking") {
        char* end = nullptr;
        long number = std::strtol(value.c_str(), &end, 10);

        if (!value.empty() && !*end)
          options.cameraTracking = number < 0 ? -1 : int32_t(std::min(number, 1L));
      }
      else if (name == "bodyturnmodwvr") {
        char* end = nullptr;
        long number = std::strtol(value.c_str(), &end, 10);

        if (!value.empty() && !*end)
          options.bodyTurn = number < 0 ? -1 : int32_t(std::min(number, 1L));
      }
      else if (name == "seatedstand") {   // 06/12 (Jogar: sentado / em pé)
        char* end = nullptr;
        long number = std::strtol(value.c_str(), &end, 10);

        if (!value.empty() && !*end)
          options.seatedStand = uint32_t(std::clamp(number, 0L, 2L));
      }
      else if (name == "menufull")   // 06/12 (the menu slimmed)
        parseBool(value, options.menuFull);
      else if (name == "gunrattle") {   // 06/12: the gun rattle's row
        char* end = nullptr;
        long number = std::strtol(value.c_str(), &end, 10);

        if (!value.empty() && !*end)
          options.gunRattle = number < 0 ? -1 : int32_t(std::min(number, 1L));
      }
      else if (name == "inputnowait") {   // 07/12 (perf0712c): the controls' 'não esperar o VD' row
        char* end = nullptr;
        long number = std::strtol(value.c_str(), &end, 10);

        if (!value.empty() && !*end)
          options.inputNoWait = number < 0 ? -1 : int32_t(std::min(number, 1L));
      }
      else if (name == "triggerhysteresis" || name == "handsmoothing" || name == "twohandfocus") {   // 07/12 (gatilho0712)
        char* end = nullptr;
        long number = std::strtol(value.c_str(), &end, 10);

        if (!value.empty() && !*end) {
          int32_t v = number < 0 ? -1 : int32_t(std::min(number, 1L));
          (name == "triggerhysteresis" ? options.triggerHysteresis : name == "handsmoothing" ? options.handSmoothing : options.twoHandFocus) = v;
        }
      }
      else if (name == "punchinward" || name == "hitstop" || name == "meleehapticbyforce") {   // 07/12 (spidy0712)
        char* end = nullptr;
        long number = std::strtol(value.c_str(), &end, 10);

        if (!value.empty() && !*end) {
          int32_t v = number < 0 ? -1 : int32_t(std::min(number, 1L));
          (name == "punchinward" ? options.punchInward : name == "hitstop" ? options.hitStop : options.meleeHapticForce) = v;
        }
      }
      else if (name == "punchcombo" || name == "punchfinisherknockdown" || name == "punchimpactsound" || name == "punchimpactfx") {   // 07/12 (combo0712)
        char* end = nullptr;
        long number = std::strtol(value.c_str(), &end, 10);

        if (!value.empty() && !*end) {
          int32_t v = number < 0 ? -1 : int32_t(std::min(number, 1L));
          (name == "punchcombo" ? options.punchCombo : name == "punchfinisherknockdown" ? options.punchFinisherKnockdown
            : name == "punchimpactsound" ? options.punchImpactSound : options.punchImpactFx) = v;
        }
      }
      else if (name == "hitstopstrength") {   // 07/12 (combo0712): percent, 50 to 200
        char* end = nullptr;
        long number = std::strtol(value.c_str(), &end, 10);

        if (!value.empty() && !*end)
          options.hitStopStrength = number < 0 ? -1 : int32_t(std::clamp(number, 50L, 200L));
      }
      else if (name == "loosegun") {   // 07/12 (armasolta0712): 'Arma solta com física'
        char* end = nullptr;
        long number = std::strtol(value.c_str(), &end, 10);

        if (!value.empty() && !*end)
          options.looseGun = number < 0 ? -1 : int32_t(std::min(number, 1L));
      }
      else if (name == "meleeaifaceon") {   // 07/12 (npcfrente0712): 'NPCs lutam de frente'
        char* end = nullptr;
        long number = std::strtol(value.c_str(), &end, 10);

        if (!value.empty() && !*end)
          options.meleeAiFaceOn = number < 0 ? -1 : int32_t(std::min(number, 1L));
      }
      else if (name == "realbullets") {   // 06/12: the real bullets' row
        char* end = nullptr;
        long number = std::strtol(value.c_str(), &end, 10);

        if (!value.empty() && !*end)
          options.realBullets = number < 0 ? -1 : int32_t(std::min(number, 1L));
      }
      else if (name == "tracerwidth") {   // 06/12: the shot tracers' thickness row (1-4 times)
        char* end = nullptr;
        long number = std::strtol(value.c_str(), &end, 10);

        if (!value.empty() && !*end)
          options.tracerWidth = number < 1 ? -1 : int32_t(std::min(number, 4L));
      }
      else if (name == "tracerlength") {   // 06/12 b: the shot tracers' length row (1 Curto, 2 Medio, 3 Longo)
        char* end = nullptr;
        long number = std::strtol(value.c_str(), &end, 10);

        if (!value.empty() && !*end)
          options.tracerLength = number < 1 ? -1 : int32_t(std::min(number, 3L));
      }
      else if (name == "bullettimemode" || name == "bullettimebutton" || name == "bullettimewrist") {   // 06/12: the bullet time's mode and button rows (06/12 d: mode 2 Pulso, the wrist row)
        char* end = nullptr;
        long number = std::strtol(value.c_str(), &end, 10);

        if (!value.empty() && !*end)
          (name == "bullettimemode" ? options.bulletTimeMode : name == "bullettimebutton" ? options.bulletTimeButton : options.bulletTimeWrist)
            = number < 0 ? -1 : int32_t(std::min(number, name == "bullettimemode" ? 2L : 1L));
      }
      else if (name == "necklock" || name == "scopemodwvr12" || name == "holsterhaptic") {   // 06/12: the session rows saved
        char* end = nullptr;
        long number = std::strtol(value.c_str(), &end, 10);

        if (!value.empty() && !*end) {
          int32_t v = number < 0 ? -1 : int32_t(std::min(number, 1L));
          (name == "necklock" ? options.neckLock : name == "scopemodwvr12" ? options.scopeModwvr12 : options.holsterHaptic) = v;
        }
      }
      else if (name == "legsteps") {
        char* end = nullptr;
        long number = std::strtol(value.c_str(), &end, 10);

        if (!value.empty() && !*end)
          options.legSteps = number < 0 ? -1 : int32_t(std::min(number, 1L));
      }
      else if (name == "handtracking") {
        char* end = nullptr;
        long number = std::strtol(value.c_str(), &end, 10);

        if (!value.empty() && !*end)
          options.handTracking = number < 0 ? -1 : int32_t(std::min(number, 1L));
      }
      else if (name == "thumbrest") {
        char* end = nullptr;
        long number = std::strtol(value.c_str(), &end, 10);

        if (!value.empty() && !*end)
          options.thumbrest = number < 0 ? -1 : int32_t(std::min(number, 1L));
      }
      else if (name == PipBoyListRefreshName)
        parseBool(value, options.pipBoyListRefresh);
      else if (name == PipBoyAlwaysOnName)
        parseBool(value, options.pipBoyAlwaysOn);
      else if (name == ParachuteThirdName)
        parseBool(value, options.parachuteThird);
      else if (name == BloodOnScreenName)
        parseBool(value, options.bloodOnScreen);
      else if (name == ModwvrBloodName)
        parseBool(value, options.modwvrBlood);
      else if (name == BloodDropsName)
        parseStep(value, 4u, options.bloodDrops);
      else if (name == ScopeSteadyName)
        parseStep(value, 4u, options.scopeSteady);
      else if (name == HeldSteadyName)
        parseStep(value, 3u, options.heldSteady);
      else if (name == FlashlightName)
        parseBool(value, options.flashlight);
      else if (name == FlashlightPowerName)
        parseStep(value, 5u, options.flashlightPower);
      else if (name == FlashlightReachName)
        parseStep(value, 4u, options.flashlightReach);
      else if (name == FlashlightBeamName)
        parseStep(value, 4u, options.flashlightBeam);
      else if (name == GunBashName)
        parseBool(value, options.gunBash);
      else if (name == GunParryName)
        parseBool(value, options.gunParry);
      else if (name == WeaponSwapName) {
        float choice = float(options.weaponSwap);
        parseFloat(value, 0.0f, 2.0f, choice);
        options.weaponSwap = uint32_t(std::lround(choice));
      }
      else if (name == LieModeName)
        parseStep(value, 3u, options.lieMode);
      else if (name == LieEyeHeightName)
        parseStep(value, 15u, options.lieEyeHeight);
      else if (name == LieEyeAheadName)
        parseStep(value, 13u, options.lieEyeAhead);
      else if (name == LieLegSpeedName)
        parseStep(value, 4u, options.lieLegSpeed);
      else if (name == LieLegSideName)
        parseStep(value, 5u, options.lieLegSide);
      else if (name == TestPilotName)
        parseBool(value, options.testPilot);
      else if (name == CoopVoiceName)
        parseBool(value, options.coopVoice);
      else if (name == NetPoseName)
        parseBool(value, options.netPose);
      else if (name == NetNpcPhysicsName)
        parseBool(value, options.netNpcPhysics);
      else if (name == NetLetPullName)
        parseBool(value, options.netLetPull);
      else if (name == NetNameTagsName)
        parseBool(value, options.netNameTags);
      else if (name == VoiceGateName)
        parseStep(value, 3, options.voiceGate);
      else if (name == GripEditName)
        parseBool(value, options.gripEdit);
      else if (name == MeleeGripEditName)
        parseBool(value, options.meleeGripEdit);
      else if (name == VatsCameraName)
        parseStep(value, 5, options.vatsCamera);
      else if (name == HoldEditName)
        parseBool(value, options.holdEdit);
      // 05/12 (fsr-certo-0512): the image mode / quality rows (-1 = not chosen: dxvk.conf's d3d9.vrImageMode / vrImageQuality rule)
      else if (name == "upscalerhost" || name == "upscalerhostquality" || name == "upscalerhostoutput") {   // 05/12 stage 1
        char* end = nullptr;
        long number = std::strtol(value.c_str(), &end, 10);

        if (!value.empty() && !*end) {
          // (05/12 quality round: the quality up to 4, native AA 1.0 and ultra quality 1.3 added)
          // (05/12 round 5: the upscaler up to 3, FSR 3.1 through the host)
          int32_t v = number < 0 ? -1 : int32_t(std::min(number, name == "upscalerhostquality" ? 4L : name == "upscalerhost" ? 3L : 2L));
          (name == "upscalerhost" ? options.upscalerHost : name == "upscalerhostquality" ? options.upscalerHostQuality : options.upscalerHostOutput) = v;
        }
      }
      else if (name == "sswcompatible") {   // 05/12 round 6b
        char* end = nullptr;
        long number = std::strtol(value.c_str(), &end, 10);

        if (!value.empty() && !*end)
          options.sswCompatible = number < 0 ? -1 : (number ? 1 : 0);
        else if (value == "true" || value == "false")
          options.sswCompatible = value == "true" ? 1 : 0;
      }
      else if (name == "upscalerhostsharpness") {   // 05/12 quality round
        char* end = nullptr;
        long number = std::strtol(value.c_str(), &end, 10);

        if (!value.empty() && !*end)
          options.upscalerHostSharpness = number < 0 ? -1 : int32_t(std::min(number, 4L));
      }
      else if (name == "modwvrimage" || name == "modwvrimageres" || name == "modwvrimagequality") {   // 08/12 (fsr4-0812)
        char* end = nullptr;
        long number = std::strtol(value.c_str(), &end, 10);

        if (!value.empty() && !*end) {
          if (name == "modwvrimage")
            options.modwvrImage = number < 0 ? -1 : (number == 1 ? 1 : 0);
          else if (name == "modwvrimageres")
            options.modwvrImageRes = number <= 0 ? -1 : int32_t(std::clamp((number + 2) / 5 * 5, 100L, 275L));
          else
            options.modwvrImageQuality = number < 0 ? -1 : int32_t(std::min(number, 2L));
        }
      }
      else if (name == "imagemode" || name == "imagequality") {
        char* end = nullptr;
        long number = std::strtol(value.c_str(), &end, 10);

        if (!value.empty() && !*end) {
          if (name == "imagemode")
            options.imageMode = number < 0 ? -1 : (number == 1 ? 1 : 0);
          else
            options.imageQuality = number < 0 ? -1 : int32_t(std::min(number, 2L));
        }
      }
      // 05/12 (vr_game_settings.cpp): the MODWVR game profile's rows (-1 = not chosen)
      else if (name == "modwvrshadows" || name == "modwvrwater" || name == "modwvrdecals" || name == "modwvrlodfades" || name == "modwvrpostprocess") {
        char* end = nullptr;
        long number = std::strtol(value.c_str(), &end, 10);
        uint32_t item = name == "modwvrshadows" ? 0 : name == "modwvrwater" ? 1 : name == "modwvrdecals" ? 2 : name == "modwvrlodfades" ? 3 : 4;

        if (!value.empty() && !*end)
          options.modwvrGame[item] = number < 0 ? -1 : (number ? 1 : 0);
      }
      // 06/12 round 19 (perf-0512): 'Aeronaves: alcance dos objetos'
      else if (name == "aircraftreach") {
        char* end = nullptr;
        long number = std::strtol(value.c_str(), &end, 10);

        if (!value.empty() && !*end)
          options.aircraftReach = int32_t(std::clamp(number, 0L, 2L));
      }
      // 06/12 round 15 (perf-0512): the VR menu's 'Sombras de personagens'
      else if (name == "actorshadows") {
        char* end = nullptr;
        long number = std::strtol(value.c_str(), &end, 10);

        if (!value.empty() && !*end)
          options.actorShadows = int32_t(std::clamp(number, 0L, 5L));
      }
      // 05/12 build A: the helicopters' rows (-1 = not chosen)
      else if (name == "heliflightmodel" || name == "helistickflying" || name == "helisensitivity" || name == "heliinvertpitch" || name == "heliautolevel"
            || name == "helihudsize" || name == "helihuddrop"
            || name == "heligunsim" || name == "heligunspread" || name == "heligunsplash" || name == "helicannonblast" || name == "helirocketshrink" || name == "heligunspeed"
            || name == "jetstickflying" || name == "jetsensitivity" || name == "jetinvertpitch" || name == "jetautovtol"
            || name == "jetarcade" || name == "jethud" || name == "jethudsize" || name == "jethuddrop"
            || name == "tankaim" || name == "tankstickmode" || name == "tankthird" || name == "tankseatbutton" || name == "tankcrewdies"
            || name == "tankhudsize" || name == "tankhuddrop" || name == "tankhud" || name == "tankseatheight") {
        char* end = nullptr;
        long number = std::strtol(value.c_str(), &end, 10);

        if (!value.empty() && !*end) {
          int32_t v = int32_t(number);

          if (name == "heliflightmodel")      options.heliFlightModel = v < 0 ? -1 : std::min(v, 1);
          else if (name == "helistickflying") options.heliStickFlying = v < 0 ? -1 : std::min(v, 1);
          else if (name == "helisensitivity") options.heliSensitivity = v < 0 ? -1 : std::clamp(v, 50, 200);
          else if (name == "heliautolevel")   options.heliAutoLevel   = v < 0 ? -1 : std::min(v, 2);   // 05/12 A2
          else if (name == "helihudsize")     options.heliHudSize     = v < 0 ? -1 : std::clamp(v, 20, 100);   // 05/12 C
          else if (name == "helihuddrop")     options.heliHudDrop     = v < 0 ? -1 : std::min(v, 40);
          else if (name == "heligunsim")      options.heliGunSim      = v < 0 ? -1 : std::min(v, 1);   // 05/12 guns
          else if (name == "heligunspread")   options.heliGunSpread   = v < 0 ? -1 : std::min(v, 6);
          else if (name == "heligunsplash")   options.heliGunSplash   = v < 0 ? -1 : std::min(v, 5);
          else if (name == "helicannonblast") options.heliCannonBlast = v < 0 ? -1 : std::min(v, 5);
          else if (name == "helirocketshrink") options.heliRocketShrink = v < 0 ? -1 : std::min(v, 1);
          else if (name == "heligunspeed")    options.heliGunSpeed    = v < 0 ? -1 : std::min(v, 2);   // 06/12
          else if (name == "jetstickflying")  options.jetStickFlying  = v < 0 ? -1 : std::min(v, 1);   // 05/12: the jet
          else if (name == "jetsensitivity")  options.jetSensitivity  = v < 0 ? -1 : std::clamp(v, 50, 200);
          else if (name == "jetinvertpitch")  options.jetInvertPitch  = v < 0 ? -1 : std::min(v, 1);
          else if (name == "jetautovtol")     options.jetAutoVtol     = v < 0 ? -1 : std::min(v, 1);
          else if (name == "tankaim")         options.tankAim         = v < 0 ? -1 : std::min(v, 3);   // 05/12 B: the personal tanks
          else if (name == "tankstickmode")   options.tankStickMode   = v < 0 ? -1 : std::min(v, 1);
          else if (name == "tankthird")       options.tankThird       = v < 0 ? -1 : std::min(v, 1);
          else if (name == "tankseatbutton")  options.tankSeatButton  = v < 0 ? -1 : std::min(v, 2);
          else if (name == "tankcrewdies")    options.tankCrewDies    = v < 0 ? -1 : std::min(v, 1);
          else if (name == "tankhudsize")     options.tankHudSize     = v < 0 ? -1 : std::clamp(v, 20, 150);   // 06/12: 100 = the game's
          else if (name == "tankhuddrop")     options.tankHudDrop     = v < 0 ? -1 : std::min(v, 45);
          else if (name == "tankhud")         options.tankHud         = v < 0 ? -1 : std::min(v, 1);
          else if (name == "tankseatheight")  options.tankSeatHeight  = v < 0 ? -1 : std::min(v, 1);   // 05/12 C
          else if (name == "tankfirealigned") options.tankFireAligned = v < 0 ? -1 : std::min(v, 1);   // 05/12 D
          else if (name == "tankhidebody")    options.tankHideBody    = v < 0 ? -1 : std::min(v, 1);
          else if (name == "tankstickspeed")  options.tankStickSpeed  = v < 0 ? -1 : std::clamp(v, 10, 240);   // 05/12 E
          else if (name == "tankrightstick")  options.tankRightStick  = v < 0 ? -1 : std::min(v, 2);   // 06/12
          else if (name == "tankblastradius") options.tankBlastRadius = v < 0 ? -1 : std::clamp(v, 4, 40);
          else if (name == "tankblastdamage") options.tankBlastDamage = v < 0 ? -1 : std::clamp(v, 50, 3000);
          else if (name == "jetarcade")       options.jetArcade       = v < 0 ? -1 : std::min(v, 1);   // 05/12 jet B
          else if (name == "jethud")          options.jetHud          = v < 0 ? -1 : std::min(v, 1);
          else if (name == "jethudsize")      options.jetHudSize      = v < 0 ? -1 : std::clamp(v, 20, 100);
          else if (name == "jethuddrop")      options.jetHudDrop      = v < 0 ? -1 : std::min(v, 40);
          else                                options.heliInvertPitch = v < 0 ? -1 : std::min(v, 1);
        }
      }
      // 03/12 (vr_ride_comfort.cpp): the vehicle comfort rows (-1 = not chosen)
      else if (name == "ridelazychase" || name == "ridelazyradius" || name == "ridehorizonground" || name == "ridehorizonair"
            || name == "riderestframe" || name == "rideperf" || name == "ridecameramode" || name == "ridechasevignette" || name == "ridereproject" || name == "ridecadence"
            || name == "ridefirstyaw" || name == "ridefirstvignette" || name == "ridechaseyaw" || name == "ridestepdeg" || name == "ridestepblink" || name == "ridefirstsway") {
        char* end = nullptr;
        long number = std::strtol(value.c_str(), &end, 10);

        if (!value.empty() && !*end) {
          int32_t v = int32_t(number);

          if (name == "ridelazychase")          options.rideLazyChase     = v < 0 ? -1 : std::min(v, 1);
          else if (name == "ridelazyradius")    options.rideLazyRadius    = v < 0 ? -1 : std::clamp(v, 50, 500);
          else if (name == "ridehorizonground") options.rideHorizonGround = v < 0 ? -1 : std::min(v, 100);
          else if (name == "ridehorizonair")    options.rideHorizonAir    = v < 0 ? -1 : std::min(v, 100);
          else if (name == "riderestframe")     options.rideRestFrame     = v < 0 ? -1 : std::min(v, 100);
          else if (name == "ridecameramode")    options.rideCameraMode    = v < 0 ? -1 : std::min(v, 6);   // 04/12 f: 3 by steps; 04/12 g: 4 no turn, 5 rigid; 08/12: 6 rigid smooth
          else if (name == "ridechasevignette") options.rideChaseVignette = v < 0 ? -1 : std::min(v, 100);
          else if (name == "ridereproject")     options.rideReproject     = v < 0 ? -1 : 0;   // 04/12 b: 2 inverted; 08/12 (menu0812): always 0 (off), the row removed
          else if (name == "ridecadence")       options.rideCadence       = v < 0 ? -1 : std::min(v, 2);   // 04/12 d
          else if (name == "ridefirstyaw")      options.rideFirstYaw      = v < 0 ? -1 : std::min(v, 4);   // 04/12 e; 04/12 f: 4 by steps
          else if (name == "ridestepdeg")       options.rideStepDeg       = v < 0 ? -1 : std::clamp(v, 15, 90);   // 04/12 f
          else if (name == "ridestepblink")     options.rideStepBlink     = v < 0 ? -1 : std::min(v, 1);
          else if (name == "ridefirstsway")     options.rideFirstSway     = v < 0 ? -1 : std::min(v, 1);   // 04/12 g
          else if (name == "ridefirstvignette") options.rideFirstVignette = v < 0 ? -1 : std::min(v, 100);
          else if (name == "ridechaseyaw")      options.rideChaseYaw      = v < 0 ? -1 : std::clamp(v, 1, 3);
          else                                  options.ridePerf          = v < 0 ? -1 : std::min(v, 3);
        }
      }
      else if (name == ProfileName)
        parseStep(value, VrProfileCount, options.profile);
      else {
        uint32_t index = 0;
        std::string field;

        if (profileField(name, index, field)) {
          VrOptions::Profile& profile = options.profiles[index];

          if (field == "calibrated")
            parseBool(value, profile.calibrated);
          else if (field == "eyeheight")
            parseMetres(value, profile.eyeHeight);
          else if (field == "shoulderheight")
            parseMetres(value, profile.shoulderHeight);
          else if (field == "span")
            parseMetres(value, profile.span);
          else if (field == "aimangle")
            parseStep(value, VrAimAngleSteps, profile.aimAngle);
          else if (field == "worldsize")
            parseStep(value, VrWorldSizeSteps, profile.worldSize);
        }
      }
    }

    // 19/11: the old resolution (a percentage per side) carried over to the nearest percentage of the area
    if (!areaSeen && options.renderScale) {
      float area = float(options.renderScale) * float(options.renderScale) / 100.0f;
      uint32_t best = 0;

      for (uint32_t i = 0; i < VrFsr3AreaSteps; i++) {
        if (std::abs(float(VrFsr3AreaPercents[i]) - area) < std::abs(float(VrFsr3AreaPercents[best]) - area))
          best = i;
      }

      options.fsr3Area = best;
      options.fsr3AreaSet = true;
    }

    // 19/11: carried over from FSR temporal 2's choices
    if (!fsr3Seen && oldQuality)
      options.fsr3Quality = std::min(options.temporalQuality + 1, VrFsr3QualitySteps - 1);

    if (!fsr3SharpSeen && oldSharp)
      options.fsr3Sharpness = std::min(VrFsr3SharpnessSteps - 1, uint32_t(std::lround(
        std::min(1.0f, VrFsrSharpnessValues[std::min(options.fsrSharpness, VrFsrSharpnessSteps - 1)]) * 0.5f * 10.0f)));
  }


  std::string vrFormatOptions(const VrOptions& options) {
    std::string text = "; Written by the VR options page in the game's Settings menu.\n[VR]\n";
    text += "SmoothTurn=";
    text += options.smoothTurn ? "1" : "0";
    text += "\n";
    text += "SmoothTurnSpeed=" + formatFloat(options.smoothTurnSpeed) + "\n";
    text += "PipBoyScale=" + formatFloat(options.pipBoyScale) + "\n";
    text += "ManualReload=";
    text += options.manualReload ? "1" : "0";
    text += "\n";
    text += "MeleeTilt=" + std::to_string(options.meleeTilt) + "\n";
    text += "PhysicalSneak=";
    text += options.physicalSneak ? "1" : "0";
    text += "\n";
    text += "Seated=";
    text += options.seated ? "1" : "0";
    text += "\n";
    text += "ScopeTint=" + std::to_string(options.scopeTint) + "\n";
    text += "ScopeMark=" + std::to_string(options.scopeMark) + "\n";
    text += "NightVisionMode=" + std::to_string(options.nightVisionMode) + "\n";
    text += "BinocularMark=" + std::to_string(options.binocularMark) + "\n";
    text += "FsrSharpness=" + std::to_string(options.fsrSharpness) + "\n";
    // 19/11: the area's square root per side, for an older build (4c4d2b2e8912) that reads RenderScale only
    text += "RenderScale=" + std::to_string(!options.fsr3AreaSet ? options.renderScale : std::clamp(uint32_t(std::lround(std::sqrt(
      double(VrFsr3AreaPercents[std::min(options.fsr3Area, VrFsr3AreaSteps - 1)])) * 10.0)), 50u, 150u)) + "\n";
    text += "MeleeDamage=" + std::to_string(options.meleeDamage) + "\n";
    text += "VertibirdCabin=" + std::to_string(options.vertibirdCabin) + "\n";
    text += std::string("VertibirdFree=") + (options.vertibirdFree ? "true" : "false") + "\n";
    text += "VertibirdModel=" + std::to_string(options.vertibirdModel) + "\n";
    text += "PlaneModel=" + std::to_string(options.planeModel) + "\n";
    text += "CarModel=" + std::to_string(options.carModel) + "\n";
    text += "PlaneLiftStearman=" + std::to_string(options.planeLiftStearman) + "\n";
    text += "PlaneLiftMaule=" + std::to_string(options.planeLiftMaule) + "\n";
    text += "PlaneSizeStearman=" + std::to_string(options.planeSizeStearman) + "\n";
    text += "PlaneSizeMaule=" + std::to_string(options.planeSizeMaule) + "\n";
    text += "VertibirdCockpit=" + std::to_string(options.vertibirdCockpit) + "\n";
    text += "Language=" + std::to_string(options.language) + "\n";
    text += "FsrContrast=" + std::to_string(options.fsrContrast) + "\n";
    text += "SharpenMode=" + std::to_string(options.sharpenMode) + "\n";
    text += "CasStrength=" + std::to_string(options.casStrength) + "\n";
    text += "Upscaler=" + std::to_string(options.upscaler) + "\n";
    text += "TemporalQuality=" + std::to_string(options.temporalQuality) + "\n";
    if (options.fsr3AreaSet)   // 19/11: not chosen: dxvk.conf's d3d9.vrRenderScale stays FSR 1's
      text += "Fsr3Area=" + std::to_string(options.fsr3Area) + "\n";
    text += "Fsr3ExtraCas=" + std::to_string(options.fsr3ExtraCas) + "\n";
    text += std::string("Fsr3SoftAlpha=") + (options.fsr3SoftAlpha ? "true" : "false") + "\n";
    text += std::string("Fsr3CleanDots=") + (options.fsr3CleanDots ? "true" : "false") + "\n";
    text += "Fsr3Msaa=" + std::to_string(options.fsr3Msaa) + "\n";
    text += "AntiAliasing=" + std::to_string(options.antiAliasing) + "\n";
    text += "Fsr3Transparency=" + std::to_string(options.fsr3Transparency) + "\n";
    text += std::string("Fsr3HandMotion=") + (options.fsr3HandMotion ? "true" : "false") + "\n";
    text += "Fsr3Quality=" + std::to_string(options.fsr3Quality) + "\n";
    text += std::string("Fsr3Sharpen=") + (options.fsr3SharpenOn ? "true" : "false") + "\n";
    text += "Fsr3Sharpness=" + std::to_string(options.fsr3Sharpness) + "\n";
    text += "Fsr3MipBias=" + std::to_string(options.fsr3MipBias) + "\n";
    text += "Fsr3Reactive=" + std::to_string(options.fsr3Reactive) + "\n";
    text += "Fsr3Near=" + std::to_string(options.fsr3Near) + "\n";
    text += std::string("Fsr3Jitter=") + (options.fsr3Jitter ? "true" : "false") + "\n";
    text += "Fsr3Velocity=" + std::to_string(options.fsr3Velocity) + "\n";
    text += std::string("Fsr3ResetOnJump=") + (options.fsr3ResetOnJump ? "true" : "false") + "\n";
    text += "ColourCool=" + std::to_string(options.colourCool) + "\n";
    text += "FogLevel=" + std::to_string(options.fogLevel) + "\n";
    text += "ColourSaturation=" + std::to_string(options.colourSaturation) + "\n";
    text += "BodyBehind=" + std::to_string(options.bodyBehind) + "\n";
    text += "ViewAbove=" + std::to_string(options.viewAbove) + "\n";
    text += "SeatedDepth=" + std::to_string(options.seatedDepth) + "\n";
    text += "LivePipBoy=";
    text += options.livePipBoy ? "1" : "0";
    text += "\n";
    text += "PipBoyInFront=";
    text += options.pipBoyInFront ? "1" : "0";
    text += "\nPipBoyWrist=";
    text += options.pipBoyWrist ? "1" : "0";
    text += "\nPipBoyGlass=";
    text += options.pipBoyGlass ? "1" : "0";
    text += "\nPipBoyHandInput=";
    text += options.pipBoyHandInput ? "1" : "0";
    if (options.menuStickLock >= 0)
      text += "\nMenuStickLock=" + std::to_string(options.menuStickLock);
    if (options.bikeTurnAssist >= 0)
      text += "\nBikeTurnAssist=" + std::to_string(options.bikeTurnAssist);
    // 06/12: the power armour's weight rows (vrPowerArmorWeight), once chosen
    if (options.paNoFall >= 0)
      text += "\nPowerArmorNoFall=" + std::to_string(options.paNoFall);
    if (options.paImpact >= 0)
      text += "\nPowerArmorImpact=" + std::to_string(options.paImpact);
    if (options.paSteps >= 0)
      text += "\nPowerArmorSteps=" + std::to_string(options.paSteps);
    if (options.paDash >= 0)
      text += "\nPowerArmorDash=" + std::to_string(options.paDash);
    text += "\nPowerArmorDashHeight=" + std::to_string(options.paDashHeight);
    text += "\nPowerArmorDashSize=" + std::to_string(options.paDashSize);
    // 06/12: the power armour helmet's inside, once chosen
    {
      static const char* const Saved[7] = { "PaHelmet", "PaHelmetGlass", "PaHelmetSize", "PaHelmetForward", "PaHelmetUp", "PaHelmetLimits", "PaHelmetInertia" };

      for (uint32_t i = 0; i < 7; i++) {
        if (options.paHelmet[i] >= 0)
          text += std::string(1, char(10)) + Saved[i] + "=" + std::to_string(options.paHelmet[i]);
      }

      if (options.paHelmetModel >= 0)
        text += std::string(1, char(10)) + "PaHelmetModel=" + std::to_string(options.paHelmetModel);
    }
    if (options.fovRender >= 0)
      text += "\nFovRender=" + std::to_string(options.fovRender);
    if (options.cameraTracking >= 0)
      text += "\nCameraTracking=" + std::to_string(options.cameraTracking);
    if (options.bodyTurn >= 0)
      text += "\nBodyTurnModwvr=" + std::to_string(options.bodyTurn);
    if (options.legSteps >= 0)
      text += "\nLegSteps=" + std::to_string(options.legSteps);
    // 06/12 (the menu slimmed): the simple / complete menu and the VR menu's former session rows
    text += std::string("\nMenuFull=") + (options.menuFull ? "1" : "0");
    text += "\nSeatedStand=" + std::to_string(options.seatedStand);   // 06/12 (Jogar: sentado / em pé)
    if (options.neckLock >= 0)
      text += "\nNeckLock=" + std::to_string(options.neckLock);
    if (options.scopeModwvr12 >= 0)
      text += "\nScopeModwvr12=" + std::to_string(options.scopeModwvr12);
    if (options.holsterHaptic >= 0)
      text += "\nHolsterHaptic=" + std::to_string(options.holsterHaptic);
    if (options.gunRattle >= 0)
      text += "\nGunRattle=" + std::to_string(options.gunRattle);
    if (options.realBullets >= 0)
      text += "\nRealBullets=" + std::to_string(options.realBullets);
    if (options.looseGun >= 0)
      text += "\nLooseGun=" + std::to_string(options.looseGun);   // 07/12 (armasolta0712)
    if (options.meleeAiFaceOn >= 0)
      text += "\nMeleeAiFaceOn=" + std::to_string(options.meleeAiFaceOn);   // 07/12 (npcfrente0712)
    if (options.punchInward >= 0)
      text += "\nPunchInward=" + std::to_string(options.punchInward);   // 07/12 (spidy0712)
    if (options.hitStop >= 0)
      text += "\nHitStop=" + std::to_string(options.hitStop);
    if (options.meleeHapticForce >= 0)
      text += "\nMeleeHapticByForce=" + std::to_string(options.meleeHapticForce);
    if (options.punchCombo >= 0)
      text += "\nPunchCombo=" + std::to_string(options.punchCombo);   // 07/12 (combo0712)
    if (options.punchFinisherKnockdown >= 0)
      text += "\nPunchFinisherKnockdown=" + std::to_string(options.punchFinisherKnockdown);
    if (options.punchImpactSound >= 0)
      text += "\nPunchImpactSound=" + std::to_string(options.punchImpactSound);
    if (options.punchImpactFx >= 0)
      text += "\nPunchImpactFx=" + std::to_string(options.punchImpactFx);
    if (options.hitStopStrength >= 0)
      text += "\nHitStopStrength=" + std::to_string(options.hitStopStrength);
    if (options.triggerHysteresis >= 0)
      text += "\nTriggerHysteresis=" + std::to_string(options.triggerHysteresis);   // 07/12 (gatilho0712)
    if (options.handSmoothing >= 0)
      text += "\nHandSmoothing=" + std::to_string(options.handSmoothing);
    if (options.twoHandFocus >= 0)
      text += "\nTwoHandFocus=" + std::to_string(options.twoHandFocus);
    if (options.inputNoWait >= 0)
      text += "\nInputNoWait=" + std::to_string(options.inputNoWait);   // 07/12 perf0712c
    if (options.tracerWidth >= 1)
      text += "\nTracerWidth=" + std::to_string(options.tracerWidth);
    if (options.tracerLength >= 1)
      text += "\nTracerLength=" + std::to_string(options.tracerLength);
    if (options.bulletTimeMode >= 0)
      text += "\nBulletTimeMode=" + std::to_string(options.bulletTimeMode);
    if (options.bulletTimeButton >= 0)
      text += "\nBulletTimeButton=" + std::to_string(options.bulletTimeButton);
    if (options.bulletTimeWrist >= 0)
      text += "\nBulletTimeWrist=" + std::to_string(options.bulletTimeWrist);
    if (options.handTracking >= 0)
      text += "\nHandTracking=" + std::to_string(options.handTracking);
    if (options.thumbrest >= 0)
      text += "\nThumbrest=" + std::to_string(options.thumbrest);
    if (options.frameGen >= 0)
      text += "\nFrameGen=" + std::to_string(options.frameGen);   // 06/12
    text += "\nPipBoyListRefresh=";
    text += options.pipBoyListRefresh ? "1" : "0";
    text += "\nPipBoyAlwaysOn=";
    text += options.pipBoyAlwaysOn ? "1" : "0";
    text += "\nParachuteThird=";
    text += options.parachuteThird ? "1" : "0";
    text += "\nBloodOnScreen=";
    text += options.bloodOnScreen ? "1" : "0";
    text += "\nModwvrBlood=";
    text += options.modwvrBlood ? "1" : "0";
    text += "\nBloodDrops=" + std::to_string(options.bloodDrops);
    text += "\nScopeSteady=" + std::to_string(options.scopeSteady);
    text += "\nHeldSteady=" + std::to_string(options.heldSteady);
    text += std::string("\nFlashlight=") + (options.flashlight ? "1" : "0");
    text += "\nFlashlightPower=" + std::to_string(options.flashlightPower);
    text += "\nFlashlightReach=" + std::to_string(options.flashlightReach);
    text += "\nFlashlightBeam=" + std::to_string(options.flashlightBeam);
    text += "\nWeaponSwap=" + std::to_string(options.weaponSwap);
    text += std::string("\nGunBash=") + (options.gunBash ? "1" : "0");
    text += std::string("\nGunParry=") + (options.gunParry ? "1" : "0");
    text += "\nLieMode=" + std::to_string(options.lieMode);
    text += "\nLieEyeHeight=" + std::to_string(options.lieEyeHeight);
    text += "\nLieEyeAhead=" + std::to_string(options.lieEyeAhead);
    text += "\nLieLegSpeed=" + std::to_string(options.lieLegSpeed);
    text += "\nLieLegSide=" + std::to_string(options.lieLegSide);
    text += "\nTestPilot=";
    text += options.testPilot ? "1" : "0";
    text += "\nCoopVoice=";
    text += options.coopVoice ? "1" : "0";
    text += "\nNetPose=";
    text += options.netPose ? "1" : "0";
    text += "\nNetNpcPhysics=";
    text += options.netNpcPhysics ? "1" : "0";
    text += "\nNetLetPull=";
    text += options.netLetPull ? "1" : "0";
    text += "\nNetNameTags=";
    text += options.netNameTags ? "1" : "0";
    text += "\nVoiceGate=" + std::to_string(options.voiceGate);
    text += "\nGripEdit=";
    text += options.gripEdit ? "1" : "0";
    text += "\nMeleeGripEdit=";
    text += options.meleeGripEdit ? "1" : "0";
    text += "\nVatsCamera=" + std::to_string(options.vatsCamera);
    text += "\nHoldEdit=";
    text += options.holdEdit ? "1" : "0";
    text += "\n";
    // 03/12 (vr_ride_comfort.cpp): only what was chosen in the menu (else dxvk.conf's d3d9.vrRide* keys rule)
    if (options.rideLazyChase >= 0)     text += "RideLazyChase=" + std::to_string(options.rideLazyChase) + "\n";
    if (options.rideLazyRadius >= 0)    text += "RideLazyRadius=" + std::to_string(options.rideLazyRadius) + "\n";
    if (options.rideHorizonGround >= 0) text += "RideHorizonGround=" + std::to_string(options.rideHorizonGround) + "\n";
    if (options.rideHorizonAir >= 0)    text += "RideHorizonAir=" + std::to_string(options.rideHorizonAir) + "\n";
    if (options.rideRestFrame >= 0)     text += "RideRestFrame=" + std::to_string(options.rideRestFrame) + "\n";
    if (options.ridePerf >= 0)          text += "RidePerf=" + std::to_string(options.ridePerf) + "\n";
    if (options.rideCameraMode >= 0)    text += "RideCameraMode=" + std::to_string(options.rideCameraMode) + "\n";
    if (options.rideChaseVignette >= 0) text += "RideChaseVignette=" + std::to_string(options.rideChaseVignette) + "\n";
    if (options.rideReproject >= 0)     text += "RideReproject=" + std::to_string(options.rideReproject) + "\n";
    if (options.heliFlightModel >= 0)   text += "HeliFlightModel=" + std::to_string(options.heliFlightModel) + "\n";   // 05/12 build A
    if (options.heliStickFlying >= 0)   text += "HeliStickFlying=" + std::to_string(options.heliStickFlying) + "\n";
    if (options.heliSensitivity >= 0)   text += "HeliSensitivity=" + std::to_string(options.heliSensitivity) + "\n";
    if (options.heliInvertPitch >= 0)   text += "HeliInvertPitch=" + std::to_string(options.heliInvertPitch) + "\n";
    if (options.heliAutoLevel >= 0)     text += "HeliAutoLevel=" + std::to_string(options.heliAutoLevel) + "\n";
    if (options.heliHudSize >= 0)       text += "HeliHudSize=" + std::to_string(options.heliHudSize) + "\n";   // 05/12 C
    if (options.heliHudDrop >= 0)       text += "HeliHudDrop=" + std::to_string(options.heliHudDrop) + "\n";
    if (options.heliGunSim >= 0)        text += "HeliGunSim=" + std::to_string(options.heliGunSim) + "\n";   // 05/12 guns
    if (options.heliGunSpread >= 0)     text += "HeliGunSpread=" + std::to_string(options.heliGunSpread) + "\n";
    if (options.heliGunSplash >= 0)     text += "HeliGunSplash=" + std::to_string(options.heliGunSplash) + "\n";
    if (options.heliCannonBlast >= 0)   text += "HeliCannonBlast=" + std::to_string(options.heliCannonBlast) + "\n";
    if (options.heliRocketShrink >= 0)  text += "HeliRocketShrink=" + std::to_string(options.heliRocketShrink) + "\n";
    if (options.heliGunSpeed >= 0)      text += "HeliGunSpeed=" + std::to_string(options.heliGunSpeed) + "\n";   // 06/12
    if (options.jetStickFlying >= 0)    text += "JetStickFlying=" + std::to_string(options.jetStickFlying) + "\n";   // 05/12: the jet
    if (options.jetSensitivity >= 0)    text += "JetSensitivity=" + std::to_string(options.jetSensitivity) + "\n";
    if (options.jetInvertPitch >= 0)    text += "JetInvertPitch=" + std::to_string(options.jetInvertPitch) + "\n";
    if (options.jetAutoVtol >= 0)       text += "JetAutoVtol=" + std::to_string(options.jetAutoVtol) + "\n";
    if (options.jetArcade >= 0)         text += "JetArcade=" + std::to_string(options.jetArcade) + "\n";   // 05/12 jet B
    if (options.jetHud >= 0)            text += "JetHud=" + std::to_string(options.jetHud) + "\n";
    if (options.jetHudSize >= 0)        text += "JetHudSize=" + std::to_string(options.jetHudSize) + "\n";
    if (options.jetHudDrop >= 0)        text += "JetHudDrop=" + std::to_string(options.jetHudDrop) + "\n";
    if (options.tankAim >= 0)           text += "TankAim=" + std::to_string(options.tankAim) + "\n";   // 05/12 B: the personal tanks
    if (options.tankStickMode >= 0)     text += "TankStickMode=" + std::to_string(options.tankStickMode) + "\n";
    if (options.tankThird >= 0)         text += "TankThird=" + std::to_string(options.tankThird) + "\n";
    if (options.tankSeatButton >= 0)    text += "TankSeatButton=" + std::to_string(options.tankSeatButton) + "\n";
    if (options.tankCrewDies >= 0)      text += "TankCrewDies=" + std::to_string(options.tankCrewDies) + "\n";
    if (options.tankHudSize >= 0)       text += "TankHudSize=" + std::to_string(options.tankHudSize) + "\n";
    if (options.tankHudDrop >= 0)       text += "TankHudDrop=" + std::to_string(options.tankHudDrop) + "\n";
    if (options.tankHud >= 0)           text += "TankHud=" + std::to_string(options.tankHud) + "\n";
    if (options.tankSeatHeight >= 0)    text += "TankSeatHeight=" + std::to_string(options.tankSeatHeight) + "\n";   // 05/12 C
    if (options.tankFireAligned >= 0)   text += "TankFireAligned=" + std::to_string(options.tankFireAligned) + "\n";   // 05/12 D
    if (options.tankHideBody >= 0)      text += "TankHideBody=" + std::to_string(options.tankHideBody) + "\n";
    if (options.tankStickSpeed >= 0)    text += "TankStickSpeed=" + std::to_string(options.tankStickSpeed) + "\n";   // 05/12 E
    if (options.tankRightStick >= 0)    text += "TankRightStick=" + std::to_string(options.tankRightStick) + "\n";   // 06/12
    if (options.tankBlastRadius >= 0)   text += "TankBlastRadius=" + std::to_string(options.tankBlastRadius) + "\n";
    if (options.tankBlastDamage >= 0)   text += "TankBlastDamage=" + std::to_string(options.tankBlastDamage) + "\n";
    if (options.rideCadence >= 0)       text += "RideCadence=" + std::to_string(options.rideCadence) + "\n";
    if (options.rideFirstYaw >= 0)      text += "RideFirstYaw=" + std::to_string(options.rideFirstYaw) + "\n";
    if (options.rideFirstVignette >= 0) text += "RideFirstVignette=" + std::to_string(options.rideFirstVignette) + "\n";
    if (options.rideChaseYaw >= 0)      text += "RideChaseYaw=" + std::to_string(options.rideChaseYaw) + "\n";
    if (options.rideStepDeg >= 0)       text += "RideStepDeg=" + std::to_string(options.rideStepDeg) + "\n";
    if (options.rideStepBlink >= 0)     text += "RideStepBlink=" + std::to_string(options.rideStepBlink) + "\n";
    if (options.rideFirstSway >= 0)     text += "RideFirstSway=" + std::to_string(options.rideFirstSway) + "\n";
    if (options.actorShadows > 0)       text += "ActorShadows=" + std::to_string(options.actorShadows) + "\n";   // 06/12 round 15
    if (options.aircraftReach > 0)      text += "AircraftReach=" + std::to_string(options.aircraftReach) + "\n";   // 06/12 round 19
    // 05/12 (vr_game_settings.cpp): only what was chosen in the menu (else dxvk.conf's d3d9.vrModwvr* keys rule)
    {
      const char* const keys[5] = { "ModwvrShadows", "ModwvrWater", "ModwvrDecals", "ModwvrLodFades", "ModwvrPostProcess" };

      for (uint32_t i = 0; i < 5; i++) {
        if (options.modwvrGame[i] >= 0)
          text += std::string(keys[i]) + "=" + std::to_string(options.modwvrGame[i]) + "\n";
      }
    }
    // 05/12 (fsr-certo-0512): only what was chosen in the menu
    if (options.imageMode >= 0)    text += "ImageMode=" + std::to_string(options.imageMode) + "\n";
    if (options.imageQuality >= 0) text += "ImageQuality=" + std::to_string(options.imageQuality) + "\n";
    // 08/12 (fsr4-0812): "Imagem: como o MODWVR (FSR 4)"
    if (options.modwvrImage >= 0)        text += "ModwvrImage=" + std::to_string(options.modwvrImage) + "\n";
    if (options.modwvrImageRes > 0)      text += "ModwvrImageRes=" + std::to_string(options.modwvrImageRes) + "\n";
    if (options.modwvrImageQuality >= 0) text += "ModwvrImageQuality=" + std::to_string(options.modwvrImageQuality) + "\n";
    // 05/12 stage 1
    if (options.upscalerHost >= 0)        text += "UpscalerHost=" + std::to_string(options.upscalerHost) + "\n";
    if (options.upscalerHostQuality >= 0) text += "UpscalerHostQuality=" + std::to_string(options.upscalerHostQuality) + "\n";
    if (options.upscalerHostOutput >= 0)  text += "UpscalerHostOutput=" + std::to_string(options.upscalerHostOutput) + "\n";
    if (options.upscalerHostSharpness >= 0) text += "UpscalerHostSharpness=" + std::to_string(options.upscalerHostSharpness) + "\n";
    if (options.sswCompatible >= 0) text += "SswCompatible=" + std::to_string(options.sswCompatible) + "\n";
    text += "Profile=" + std::to_string(options.profile) + "\n";

    for (uint32_t i = 0; i < VrProfileCount; i++) {
      const VrOptions::Profile& profile = options.profiles[i];
      std::string prefix = "P" + std::to_string(i + 1);
      text += prefix + "Calibrated=" + (profile.calibrated ? "1" : "0") + "\n";
      text += prefix + "EyeHeight=" + formatFloat(profile.eyeHeight) + "\n";
      text += prefix + "ShoulderHeight=" + formatFloat(profile.shoulderHeight) + "\n";
      text += prefix + "Span=" + formatFloat(profile.span) + "\n";
      text += prefix + "AimAngle=" + std::to_string(profile.aimAngle) + "\n";
      text += prefix + "WorldSize=" + std::to_string(profile.worldSize) + "\n";
    }

    return text;
  }

}
