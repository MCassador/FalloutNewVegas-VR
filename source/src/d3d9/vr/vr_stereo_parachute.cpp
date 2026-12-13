#include <algorithm>
#include <cmath>

#include "vr_power_armor.h"
#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_audio_device.h"
#include "vr_game_addresses.h"
#include "vr_game_memory.h"
#include "vr_math.h"
#include "vr_net.h"
#include "vr_nvse.h"
#include "vr_stereo_renderer.h"
#include "vr_titan_sounds.h"
#include "vr_weapon_hand.h"

namespace dxvk {

  // 09/11 (user, a mod's pictures: "does the game have a parachute? ... a pull like a cord"): the game's gravity and fall damage left to it until the cord is pulled: a hand
  // at a shoulder, its grip held and pulled down. Then the character falls by the velocity set here, as long as the canopy stays over him. The canopy's model comes
  // from the player's own copy of a mod (extract_canopy.py): without it, the same fall, no picture
  namespace {

    enum ChuteState : int32_t { ChuteIdle, ChuteFalling, ChuteOpen };

    constexpr float FallsFrom      = 15.0f;   // m over the ground
    constexpr float FallingSpeed   = 5.0f;    // m/s down, this long, is a fall and no step or jump
    constexpr float FallingFor     = 0.25f;
    constexpr float ShoulderReach  = 0.32f;   // m from a shoulder to start pulling
    constexpr float PullLength     = 0.18f;   // m down
    constexpr float PullTime       = 1.5f;    // s for it
    constexpr float OpensIn        = 1.3f;    // s: it opens and slows him down
    constexpr float SinkSpeed      = 4.5f;    // m/s down under it
    constexpr float SinkFast       = 6.5f;
    constexpr float SinkSlow       = 3.0f;
    constexpr float GlideSpeed     = 7.0f;    // m/s along his heading under it
    constexpr float GlideFast      = 11.0f;
    constexpr float GlideSlow      = 1.5f;
    constexpr float SideSpeed      = 3.5f;
    constexpr float LandsAt        = 0.45f;   // m over the ground
    constexpr float VelocityUnits  = 10.0f;   // SetActorVelocity's, to the m/s
    constexpr uintptr_t RefRenderState  = 0x64;
    constexpr uintptr_t RenderStateRoot = 0x14;
    constexpr float EjectFrom      = 8.0f;    // m over the floor: under it no parachute would open in time
    constexpr float ChaseBack      = 6.0f;    // m behind him: all of its 6 m of width in sight
    constexpr float ChaseUp        = 2.4f;    // m over his feet
    constexpr float ChaseEase      = 0.3f;    // s

    void* g_flyScript = nullptr;
    void* g_gravityScript = nullptr;
    void* g_getGravityScript = nullptr;
    bool  g_scriptsTried = false;

    bool chuteScripts() {
      if (!g_scriptsTried) {
        g_scriptsTried = true;
        g_flyScript = vrNvseCompile("ref rWho\nfloat fA\nfloat fB\nfloat fC\nBegin Function { rWho, fA, fB, fC }\n"
          "rWho.SetActorVelocity X fA\nrWho.SetActorVelocity Y fB\nrWho.SetActorVelocity Z fC\nrWho.ResetFallTime\nEnd\n");
        g_gravityScript = vrNvseCompile("ref rWho\nfloat fA\nfloat fB\nfloat fC\nBegin Function { rWho, fA, fB, fC }\nrWho.SetActorGravityMult fA\nrWho.ResetFallTime\nEnd\n");
        g_getGravityScript = vrNvseCompile("ref rWho\nfloat f\nBegin Function { rWho }\nset f to rWho.GetActorGravityMult\nSetFunctionValue f\nEnd\n");

        if (!g_flyScript || !g_gravityScript || !g_getGravityScript)
          Logger::warn("VR: Parachute: its scripts did not compile (JIP LN and JohnnyGuitar NVSE?), it does not open");
      }

      return g_flyScript && g_gravityScript && g_getGravityScript;
    }

    bool g_thirdPerson = false;
    bool g_wantsThird = false;

    // 13/11 (user: "on the parachute, opening the Pip-Boy, the hand goes off and stretches"; the log: in the view from
    // behind the eyes are 6 m back and 2.4 m up of him, the Pip-Boy opened, the game put its camera on Camera1st by
    // itself and the first-person model was drawn under the headset, its hands at the controllers by the eyes:
    // "Arms: ... the left hand 5.04 m, the right 5.06 m past the forearm's end; the shoulders the game's (the body's
    // 6.08 / 5.94 m from the game's)"): while the Pip-Boy opens, is open or closes, the first-person view; the view
    // chosen comes back once it is closed (d3d9.vrParachutePipBoyFirst)
    bool g_pipBoyFirst = true;
    bool g_pipBoyFirstHeld = false;
    uint32_t g_pipBoyFirstLogs = 0;
    // 14/11: lines of the cord's diagnosis (online "it does not work": what the hands did, why a fall was not taken)
    uint32_t g_cordLogs = 0;
    uint32_t g_fallLogs = 0;

  }


  void vrSetParachutePipBoyFirst(bool on) {
    g_pipBoyFirst = on;
    Logger::info(on ? "VR: Parachute: the Pip-Boy opened in the view from behind switches to the first-person view until it closes (d3d9.vrParachutePipBoyFirst = True)"
                    : "VR: Parachute: the Pip-Boy opened in the view from behind keeps that view (the arms stretch to the camera 6 m back; d3d9.vrParachutePipBoyFirst = False)");
  }


  bool vrParachuteThirdPerson() {
    // 18/11: the power armour's third person (vr_power_armor.cpp) is the same view for everyone who asks: the comfort settings keep it,
    // the body is shown, the head does not turn it, our pose is not sent
    return g_thirdPerson || vrPowerArmorThirdActive();
  }

  void vrParachuteSetThirdPerson(bool third) {
    g_thirdPerson = third;
  }

  bool vrParachuteWantsThird() {
    return g_wantsThird;
  }

  void vrSetParachuteWantsThird(bool third) {
    g_wantsThird = third;
  }


  void VrStereoRenderer::setParachuteView(uintptr_t player, bool third) {
    if (third == m_chuteViewThird)
      return;

    m_chuteViewThird = third;
    m_chuteAfter = 1.5f;
    vrParachuteSetThirdPerson(third);

    // The game's own switch, the one its key calls (none while a game is loading: it comes up in the first, kept so)
    if (player)
      reinterpret_cast<void (__thiscall*)(uintptr_t, uint8_t)>(VrGame::SetFirstPerson)(player, third ? 0 : 1);

    Logger::info(third ? "VR: Parachute: the third-person view" : "VR: Parachute: the first-person view");
  }


  void VrStereoRenderer::setParachuteAnim(uintptr_t player, int32_t anim) {
    if (anim == m_chuteAnim)
      return;

    // kNVSE's, as the mod plays them on the character: over all his bones, eased in and out. Without it, the game's own fall
    static void* script = nullptr;
    static bool tried = false;

    if (!tried) {
      tried = true;
      script = vrNvseCompile("ref rWho\nfloat fA\nfloat fB\nfloat fC\nint iOk\nBegin Function { rWho, fA, fB, fC }\n"
        "if fA == 1\nlet iOk := rWho.ActivateAnim \"meshes\\characters\\_male\\idleanims\\CodexSkydiving\\Skydive_BellyFly_Idle_01.kf\" 0 10 1 1 0.32\n"
        "elseif fA == 2\nlet iOk := rWho.ActivateAnim \"meshes\\characters\\_male\\idleanims\\CodexSkydiving\\Skydive_CanopyRide_Idle_01.kf\" 0 10 1 1 0.32\n"
        "elseif fA == -1\nlet iOk := rWho.DeactivateAnim \"meshes\\characters\\_male\\idleanims\\CodexSkydiving\\Skydive_BellyFly_Idle_01.kf\" 0.32\n"
        "elseif fA == -2\nlet iOk := rWho.DeactivateAnim \"meshes\\characters\\_male\\idleanims\\CodexSkydiving\\Skydive_CanopyRide_Idle_01.kf\" 0.32\n"
        "endif\nEnd\n");

      if (!script)
        Logger::warn("VR: Parachute: its pose's script did not compile (kNVSE?): in the third person the game's own fall");
    }

    if (script && player) {
      if (m_chuteAnim)
        vrNvseRunRefNumbers(script, reinterpret_cast<void*>(player), float(-m_chuteAnim), 0.0f, 0.0f);

      if (anim)
        vrNvseRunRefNumbers(script, reinterpret_cast<void*>(player), float(anim), 0.0f, 0.0f);
    }

    m_chuteAnim = anim;
    Logger::info(str::format("VR: Parachute: the pose ", anim == 2 ? "under the canopy" : anim == 1 ? "falling" : "off"));
  }


  void VrStereoRenderer::updateParachuteCamera(VrGameStateKind state, float dt) {
    // Where the body is turned: the right stick's alone (the game's camera has the head taken out of it)
    const VrVector3& way = m_gameCameraPose.forward;

    if (state == VrGameStateKind::InGame && way.x * way.x + way.y * way.y > 1e-4f)
      m_chuteBodyYaw = std::atan2(way.x, way.y);

    m_chuteAfter = std::max(m_chuteAfter - dt, 0.0f);

    uintptr_t object = VrGameMemory::readable(VrGame::Player, sizeof(uintptr_t)) ? *reinterpret_cast<const uintptr_t*>(VrGame::Player) : 0;

    if (!m_chuteViewThird || !object) {
      m_chuteHasCamYaw = false;
      return;
    }

    // Level behind him, the head looking round from there, as the aircraft's chase view
    if (!m_chuteHasCamYaw) {
      m_chuteCamYaw = m_chuteBodyYaw;
      m_chuteHasCamYaw = true;
    }

    float k = 1.0f - std::exp(-std::max(dt, 0.0f) / ChaseEase);
    m_chuteCamYaw = std::remainder(m_chuteCamYaw + std::remainder(m_chuteBodyYaw - m_chuteCamYaw, 6.2831853f) * k, 6.2831853f);

    const float u = VrGameUnitsPerMetre;
    float s = std::sin(m_chuteCamYaw), c = std::cos(m_chuteCamYaw);
    VrVector3 feet = *reinterpret_cast<const VrVector3*>(object + VrGame::RefLocation);

    // 09/11 (user: "the parachute shakes with the frames"): where the model is drawn, not where the player is (they can differ by a frame's move, 10 cm under it): the eyes and
    // the canopy on the model itself, nothing to shake between the three. (Hidden until the view changed, it can still be far away for a frame)
    uintptr_t state3D = VrGameMemory::readable(object + RefRenderState, sizeof(uintptr_t)) ? *reinterpret_cast<const uintptr_t*>(object + RefRenderState) : 0;
    uintptr_t root = state3D && VrGameMemory::readable(state3D + RenderStateRoot, sizeof(uintptr_t)) ? *reinterpret_cast<const uintptr_t*>(state3D + RenderStateRoot) : 0;

    if (root && VrGameMemory::readable(root + VrGame::ObjectWorldTranslation, sizeof(VrVector3))) {
      VrVector3 drawn = *reinterpret_cast<const VrVector3*>(root + VrGame::ObjectWorldTranslation);

      if (vrLength(drawn - feet) < 3.0f * u)
        feet = drawn;
    }

    m_chuteAt = feet;
    m_gameCameraPose.forward  = { s, c, 0.0f };
    m_gameCameraPose.up       = { 0.0f, 0.0f, 1.0f };
    m_gameCameraPose.right    = { c, -s, 0.0f };
    m_gameCameraPose.position = feet - m_gameCameraPose.forward * (ChaseBack * u) + VrVector3 { 0.0f, 0.0f, ChaseUp * u };
  }


  // 09/11 (user: "if I jump with the parachute he has to jump with it too"): the passengers out of the aircraft with him, each at his side and a little behind, falling as he falls,
  // opening when he opens (or near the ground by themselves), going where he goes by the same velocity and its pose, the mod's, and landing on their own. In a save of it: let go
  void VrStereoRenderer::updateParachuteRiders(VrGameStateKind state, float dt) {
    constexpr float OpensNear = 40.0f, RiderTopFall = 60.0f, CatchUp = 0.5f, RiderTopSpeed = 14.0f;
    const float u = VrGameUnitsPerMetre;
    static void* startScript = nullptr, *poseScript = nullptr, *turnScript = nullptr, *landScript = nullptr, *recoverScript = nullptr, *forgetScript = nullptr;
    static bool tried = false;

    if (!tried) {
      tried = true;
      const char* head = "ref rWho\nfloat fA\nfloat fB\nfloat fC\nint iOk\nint iI\nref rF\nBegin Function { rWho, fA, fB, fC }\n";
      startScript = vrNvseCompile((std::string(head) + "rWho.Enable 0\nrWho.SetRestrained 0\nrWho.SetPos X fA\nrWho.SetPos Y fB\nrWho.SetPos Z fC\nrWho.SetActorGravityMult 0\nrWho.ResetFallTime\nEnd\n").c_str());
      turnScript  = vrNvseCompile((std::string(head) + "rWho.SetAngle Z fA\nEnd\n").c_str());
      landScript  = vrNvseCompile((std::string(head) + "rWho.SetActorGravityMult 1\nrWho.SetRestrained 0\nrWho.ResetFallTime\nEnd\n").c_str());
      forgetScript = vrNvseCompile((std::string(head) + "set iI to fA\nPlayer.AuxVarErase \"FNVVRChuter\" iI\nEnd\n").c_str());
      poseScript  = vrNvseCompile((std::string(head) +
        "if fA == 1\nlet iOk := rWho.ActivateAnim \"meshes\\characters\\_male\\idleanims\\CodexSkydiving\\Skydive_BellyFly_Idle_01.kf\" 0 10 1 1 0.32\n"
        "elseif fA == 2\nlet iOk := rWho.ActivateAnim \"meshes\\characters\\_male\\idleanims\\CodexSkydiving\\Skydive_CanopyRide_Idle_01.kf\" 0 10 1 1 0.32\n"
        "elseif fA == -1\nlet iOk := rWho.DeactivateAnim \"meshes\\characters\\_male\\idleanims\\CodexSkydiving\\Skydive_BellyFly_Idle_01.kf\" 0.32\n"
        "elseif fA == -2\nlet iOk := rWho.DeactivateAnim \"meshes\\characters\\_male\\idleanims\\CodexSkydiving\\Skydive_CanopyRide_Idle_01.kf\" 0.32\n"
        "endif\nEnd\n").c_str());
      recoverScript = vrNvseCompile((std::string(head) +
        "set iI to 0\nwhile iI < 5\nlet rF := rWho.AuxVarGetRef \"FNVVRChuter\" iI\nif IsFormValid rF\nrF.SetActorGravityMult 1\nrF.SetRestrained 0\nrF.ResetFallTime\nrF.MoveTo rWho 150 0 0\nendif\nlet iI += 1\nloop\n"
        "rWho.AuxVarErase \"FNVVRChuter\"\nEnd\n").c_str());

      if (!startScript || !landScript)
        Logger::warn("VR: Parachute: the passengers' scripts did not compile: they do not jump with him");
    }

    if (state == VrGameStateKind::Loading || state == VrGameStateKind::MainMenu) {
      // (10/11: the passengers' five; the other players' are vr_net.cpp's)
      for (uint32_t i = 0; i < 5; i++)
        vrParachuteSetRider(i, false, { }, 0.0f, 0.0f);

      m_chuteRiders.clear();
      m_chuteRidersRecover = true;
      return;
    }

    uintptr_t object = VrGameMemory::readable(VrGame::Player, sizeof(uintptr_t)) ? *reinterpret_cast<const uintptr_t*>(VrGame::Player) : 0;

    if (!object || state != VrGameStateKind::InGame)
      return;

    // A save made with them in the air: on their feet beside him
    if (m_chuteRidersRecover) {
      m_chuteRidersRecover = false;

      if (recoverScript)
        vrNvseRunRefNumbers(recoverScript, reinterpret_cast<void*>(object), 0.0f, 0.0f, 0.0f);
    }

    const VrVector3 feet = *reinterpret_cast<const VrVector3*>(object + VrGame::RefLocation);
    float s = std::sin(m_chuteBodyYaw), c = std::cos(m_chuteBodyYaw);
    const VrVector3 forward = { s, c, 0.0f }, right = { c, -s, 0.0f };

    // Each his place: 9 m to a side and 4 behind, the next pairs further out, a little higher
    auto placeOf = [&] (uint32_t n, const VrVector3& at) {
      float side = (n % 2 ? -9.0f : 9.0f) * float(n / 2 + 1);
      return at + right * (side * u) - forward * (4.0f * float(n / 2 + 1) * u) + VrVector3 { 0.0f, 0.0f, 2.0f * float(n + 1) * u };
    };

    static void* keepScript = vrNvseCompile("ref rWho\nfloat fA\nfloat fB\nfloat fC\nint iI\nBegin Function { rWho, fA, fB, fC }\nset iI to fA\nPlayer.AuxVarSetRef \"FNVVRChuter\" rWho iI\nEnd\n");

    // 09/11 (user: "when I shoot the NPC's aircraft down he comes out by parachute"): the test pilot, on his own, the last place of the save's list
    {
      uintptr_t jumper = 0;
      VrVector3 jumpedAt = { };
      float heading = 0.0f;

      if (vrNetTakeBotJumper(jumper, jumpedAt, heading)) {
        if (m_chuteRiders.size() + 1 < VrWeaponHand::MostChutes) {
          VrChuteRider rider;
          rider.reference = jumper;
          rider.place = 4;
          rider.alone = true;
          rider.heading = heading;
          rider.creature = *reinterpret_cast<const uint8_t*>(jumper + 4) == 0x3C;
          m_chuteRiders.push_back(rider);

          if (keepScript)
            vrNvseRunRefNumbers(keepScript, reinterpret_cast<void*>(jumper), 4.0f, 0.0f, 0.0f);

          Logger::info("VR: Parachute: the test pilot jumps out of his aircraft, shot down");
        } else {
          vrNetBotJumperDown();
        }
      }
    }

    std::vector<uintptr_t> jumpers;
    VrVector3 from = { };

    if (m_aircraft.vertibirdTakeJumpers(jumpers, from) && startScript) {
      for (uintptr_t reference : jumpers) {
        VrChuteRider rider;
        rider.reference = reference;
        rider.place = uint32_t(m_chuteRiders.size());
        rider.creature = *reinterpret_cast<const uint8_t*>(reference + 4) == 0x3C;
        VrVector3 at = placeOf(rider.place, from);
        vrNvseRunRefNumbers(startScript, reinterpret_cast<void*>(reference), at.x, at.y, at.z);
        m_chuteRiders.push_back(rider);
      }

      // In the list to be let go of, if a save is made in the air
      if (keepScript) {
        for (const VrChuteRider& rider : m_chuteRiders)
          vrNvseRunRefNumbers(keepScript, reinterpret_cast<void*>(rider.reference), float(rider.place), 0.0f, 0.0f);
      }
    }

    // In its own aircraft's way out he has not come back up yet (the test pilot on his own goes on)
    bool held = vrAircraftPiloting() || m_aircraft.vertibirdCabin();

    if (m_chuteRiders.empty())
      return;

    for (size_t i = m_chuteRiders.size(); i-- > 0;) {
      VrChuteRider& rider = m_chuteRiders[i];

      if (held && !rider.alone)
        continue;

      void* who = reinterpret_cast<void*>(rider.reference);
      VrVector3 at = *reinterpret_cast<const VrVector3*>(rider.reference + VrGame::RefLocation);
      float down = rider.hasZ ? (rider.lastZ - at.z) / (dt * u) : 0.0f;
      rider.lastZ = at.z;
      rider.hasZ = true;
      rider.speed += (down - rider.speed) * std::min(1.0f, dt * 10.0f);

      rider.rayWait -= dt;

      if (rider.rayWait <= 0.0f && m_weaponHand) {
        rider.rayWait = 0.1f;
        constexpr float Reach = 12000.0f, Under = 4.0f;
        float fraction = 1.0f;
        rider.height = m_weaponHand->titanRay(at - VrVector3 { 0.0f, 0.0f, Under }, at - VrVector3 { 0.0f, 0.0f, Reach }, fraction)
          ? (Under + fraction * (Reach - Under)) / u : Reach / u;
      }

      rider.flown += dt;

      bool opens = rider.alone ? rider.height < OpensNear || rider.flown > 2.0f
                               : m_chuteState == ChuteOpen || rider.height < OpensNear || (m_chuteState == ChuteIdle && rider.flown > 1.5f);

      if (!rider.open && opens) {
        rider.open = true;
        rider.openTime = 0.0f;

        if (!rider.alone)
          vrTitanSound("chute_inflate", 0.35f);
        Logger::info(str::format("VR: Parachute: a passenger's opened, ", rider.height, " m over the ground"));
      }

      // Towards his place at the player's side, along his heading
      VrVector3 place = placeOf(rider.place, feet);
      float gapX = (place.x - at.x) / u * CatchUp, gapY = (place.y - at.y) / u * CatchUp;
      float gap = std::sqrt(gapX * gapX + gapY * gapY);

      if (gap > RiderTopSpeed) {
        gapX *= RiderTopSpeed / gap;
        gapY *= RiderTopSpeed / gap;
      }

      // On his own: along his heading, a little, falling as anything falls until it opens
      if (rider.alone) {
        float drift = rider.open ? 2.5f : 6.0f;
        gapX = std::sin(rider.heading) * drift;
        gapY = std::cos(rider.heading) * drift;
      }

      float wantFall, opened = 0.0f;

      if (rider.alone && !rider.open) {
        wantFall = std::clamp(rider.flown * 9.8f, 4.0f, RiderTopFall);
      } else if (rider.open) {
        rider.openTime += dt;
        opened = std::min(rider.openTime / OpensIn, 1.0f);
        // Higher than his place he comes down a little faster, lower a little slower
        wantFall = rider.alone ? SinkSpeed : std::clamp(SinkSpeed + (at.z - place.z) / u * 0.2f, SinkSlow, SinkFast + 1.5f);
        gapX *= opened;
        gapY *= opened;
      } else {
        wantFall = std::clamp(m_chuteSpeed + (at.z - place.z) / u * 0.3f, 12.0f, RiderTopFall);
      }

      float ease = std::min(1.0f, dt * 2.4f);
      rider.fall  += (wantFall - rider.fall) * ease;
      rider.moveX += (gapX - rider.moveX) * ease;
      rider.moveY += (gapY - rider.moveY) * ease;

      int32_t pose = rider.creature ? 0 : rider.open ? 2 : 1;

      if (pose != rider.anim && poseScript) {
        if (rider.anim)
          vrNvseRunRefNumbers(poseScript, who, float(-rider.anim), 0.0f, 0.0f);

        if (pose)
          vrNvseRunRefNumbers(poseScript, who, float(pose), 0.0f, 0.0f);

        rider.anim = pose;
      }

      // His canopy on what is drawn of him
      VrVector3 drawn = at;
      uintptr_t state3D = VrGameMemory::readable(rider.reference + RefRenderState, sizeof(uintptr_t)) ? *reinterpret_cast<const uintptr_t*>(rider.reference + RefRenderState) : 0;
      uintptr_t root = state3D && VrGameMemory::readable(state3D + RenderStateRoot, sizeof(uintptr_t)) ? *reinterpret_cast<const uintptr_t*>(state3D + RenderStateRoot) : 0;

      if (root && VrGameMemory::readable(root + VrGame::ObjectWorldTranslation, sizeof(VrVector3))) {
        VrVector3 world = *reinterpret_cast<const VrVector3*>(root + VrGame::ObjectWorldTranslation);

        if (vrLength(world - at) < 3.0f * u)
          drawn = world;
      }

      float facing = rider.alone ? rider.heading : m_chuteBodyYaw;
      vrParachuteSetRider(uint32_t(i), rider.open, drawn, facing, opened * opened * (3.0f - 2.0f * opened));

      // Not moving, high up: the velocity does not reach him: down by his position instead. Not moving, near the ground: down on something
      // 10/11 (the log: one "landed" 150 m up, on something in the air under him): only once he no longer falls
      bool landed = rider.open && ((rider.height < LandsAt && rider.speed < 2.0f) || (rider.openTime > 1.5f && rider.speed < 0.6f && rider.height < 3.0f));
      landed = landed || (rider.alone && rider.flown > 150.0f);

      if (rider.open && rider.openTime > 1.5f && rider.speed < 0.6f && rider.height >= 3.0f && !rider.byPlace) {
        rider.byPlace = true;
        Logger::warn("VR: Parachute: a passenger does not take the velocity: moved by his position");
      }

      if (landed) {
        if (chuteScripts())
          vrNvseRunRefNumbers(g_flyScript, who, 0.0f, 0.0f, 0.0f);

        if (rider.anim && poseScript)
          vrNvseRunRefNumbers(poseScript, who, float(-rider.anim), 0.0f, 0.0f);

        if (landScript)
          vrNvseRunRefNumbers(landScript, who, 0.0f, 0.0f, 0.0f);

        if (forgetScript)
          vrNvseRunRefNumbers(forgetScript, who, float(rider.place), 0.0f, 0.0f);

        if (rider.alone) {
          vrNetBotJumperDown();
          Logger::info("VR: Parachute: the test pilot landed");
        } else {
          vrTitanSound("chute_land", 0.35f);
          Logger::info(str::format("VR: Parachute: a passenger landed, ", rider.height, " m over what is under him, falling at ", rider.speed, " m/s, ", rider.flown, " s after the jump"));
        }

        // The canopies follow the list: the ones after it move down by one
        m_chuteRiders.erase(m_chuteRiders.begin() + i);

        for (uint32_t k = uint32_t(m_chuteRiders.size()); k < 5; k++)
          vrParachuteSetRider(k, false, { }, 0.0f, 0.0f);

        continue;
      }

      if (rider.byPlace) {
        VrVector3 next = at + VrVector3 { rider.moveX, rider.moveY, -rider.fall } * (dt * u);
        vrNvseRunRefNumbers(startScript, who, next.x, next.y, next.z);
      } else if (chuteScripts()) {
        vrNvseRunRefNumbers(g_flyScript, who, rider.moveX * VelocityUnits, rider.moveY * VelocityUnits, -rider.fall * VelocityUnits);
      }

      rider.turnWait -= dt;

      if (rider.turnWait <= 0.0f && turnScript) {
        rider.turnWait = 0.1f;
        float degrees = std::remainder(facing, 6.2831853f) * 57.29578f;
        vrNvseRunRefNumbers(turnScript, who, degrees < 0.0f ? degrees + 360.0f : degrees, 0.0f, 0.0f);
      }
    }
  }


  void VrStereoRenderer::updateParachute(const VrInputState& input, VrGameStateKind state, float dt) {
    using namespace VrGame;
    const float u = VrGameUnitsPerMetre;
    dt = std::clamp(dt, 0.001f, 0.1f);
    updateParachuteRiders(state, dt);

    auto setWind = [] (bool dive, bool canopy, float speed) {
      vrAudioLoop(2, "Data\\Sound\\fx\\CodexSkydiving\\wind_dive.wav", dive, -9.0f + std::min(speed, 40.0f) * 0.2f, 1.0f);
      vrAudioLoop(3, "Data\\Sound\\fx\\CodexSkydiving\\wind_canopy.wav", canopy, -6.0f, 1.0f);
    };

    uintptr_t object = VrGameMemory::readable(VrGame::Player, sizeof(uintptr_t)) ? *reinterpret_cast<const uintptr_t*>(VrGame::Player) : 0;

    // A game loaded under it: as it was before
    if (state == VrGameStateKind::Loading || state == VrGameStateKind::MainMenu) {
      m_chuteRestoreGravity = m_chuteRestoreGravity || m_chuteState == ChuteOpen;
      m_chuteState = ChuteIdle;
      m_chuteHasZ = false;
      m_chuteDownFor = 0.0f;
      setParachuteView(0, false);
      m_chuteAnim = 0;
      m_chuteAsking = false;
      m_chuteEjectIn = 0.0f;
      vrParachuteSet(false, { }, 0.0f, 0.0f);
      setWind(false, false, 0.0f);
      return;
    }

    // 13/11: the Pip-Boy up (asked, opening, open, closing) in the view from behind: the first-person view meanwhile. Open,
    // the game is in its menu and already in the first person by itself (no game call then: only our eyes come back)
    bool pipBoyUp = g_pipBoyFirst && (state == VrGameStateKind::PipBoy || m_pipBoyControl.state() != VrPipBoyState::Closed);

    if (pipBoyUp != g_pipBoyFirstHeld) {
      if (pipBoyUp && m_chuteViewThird) {
        g_pipBoyFirstHeld = true;
        setParachuteView(state == VrGameStateKind::InGame ? object : 0, false);

        if (g_pipBoyFirstLogs++ < 40)
          Logger::info(str::format("VR: Parachute: the Pip-Boy ", state == VrGameStateKind::PipBoy ? "open" : "opening",
            " in the view from behind: the first-person view until it closes (the arms on the body, not 6 m back at the camera)"));
      } else if (!pipBoyUp && g_pipBoyFirstHeld) {
        g_pipBoyFirstHeld = false;

        if (g_pipBoyFirstLogs++ < 40)
          Logger::info(str::format("VR: Parachute: the Pip-Boy closed: the view chosen comes back (",
            m_chuteState != ChuteIdle && vrParachuteWantsThird() ? "from behind" : "first person", ")"));
      }
    }

    if (!object || state != VrGameStateKind::InGame) {
      setWind(false, false, 0.0f);
      showCabinPrompt(std::string(), input, VrHand::Right);
      return;
    }

    // 14/11 (user: "bugs when I die"; log 1411 L8789-L8808: shot down, dead 'life state 1' while getting out, then the parachute
    // "ejected: it opens by itself", "opened at 1.4 m", flown and "landed" with the dead player, the co-op told "parachute"): dead, the
    // canopy shut, its view and pose off, a pending eject dropped (else it opened after the load) (d3d9.vrChuteNoDead)
    if (vrChuteNoDead() && vrPlayerDeadNow()) {
      bool any = m_chuteState != ChuteIdle || m_chuteEjectIn != 0.0f || m_chuteAsking;
      bool ejectDropped = m_aircraft.vertibirdTakeEject();
      ejectDropped = vrNetTakeRideEject() || ejectDropped;

      if (m_chuteState == ChuteOpen && chuteScripts()) {
        vrNvseRunRefNumbers(g_flyScript, reinterpret_cast<void*>(object), 0.0f, 0.0f, 0.0f);
        vrNvseRunRefNumbers(g_gravityScript, reinterpret_cast<void*>(object), m_chuteGravity, 0.0f, 0.0f);
      }

      if (any || ejectDropped)
        Logger::info(str::format("VR: Parachute: the player is dead: ", m_chuteState == ChuteOpen ? "the canopy shut" : "no parachute",
          ejectDropped ? ", the eject asked dropped" : "", " (d3d9.vrChuteNoDead)"));

      m_chuteState = ChuteIdle;
      m_chuteDownFor = 0.0f;
      m_chuteEjectIn = 0.0f;
      m_chuteAsking = false;
      m_chuteArmed[0] = m_chuteArmed[1] = false;
      vrParachuteSet(false, { }, 0.0f, 0.0f);
      setWind(false, false, 0.0f);
      showCabinPrompt(std::string(), input, VrHand::Right);

      if (m_chuteViewThird || m_chuteAnim != 0) {
        setParachuteView(object, false);
        setParachuteAnim(object, 0);
      }

      return;
    }

    if (m_chuteRestoreGravity && chuteScripts()) {
      m_chuteRestoreGravity = false;
      vrNvseRunRefNumbers(g_gravityScript, reinterpret_cast<void*>(object), m_chuteGravity, 0.0f, 0.0f);
    }

    VrVector3 feet = *reinterpret_cast<const VrVector3*>(object + RefLocation);
    float downSpeed = m_chuteHasZ ? (m_chuteLastZ - feet.z) / (dt * u) : 0.0f;
    m_chuteLastZ = feet.z;
    m_chuteHasZ = true;
    m_chuteSpeed += (downSpeed - m_chuteSpeed) * std::min(1.0f, dt * 10.0f);

    // The cord: either hand
    auto pulled = [&] () {
      bool any = false;
      VrVector3 side = vrRotate(m_headPose.orientation, VrVector3 { 1.0f, 0.0f, 0.0f });
      side.y = 0.0f;
      float length = vrLength(side);
      side = length > 1e-3f ? side * (1.0f / length) : VrVector3 { 1.0f, 0.0f, 0.0f };

      for (uint32_t i = 0; i < 2; i++) {
        VrHand hand = i ? VrHand::Left : VrHand::Right;
        const VrControllerState& controller = input.controllers[uint32_t(hand)];
        // 05/12 build A: a hand on the personal helicopters' collective / cyclic is flying, never pulling the cord
        bool grip = input.actions.isPressed(i ? VrAction::TwoHandGrip : VrAction::Grab) && controller.isActive && !vrAircraftHeliHandleHeld(i ? 0u : 1u);
        VrVector3 at = controller.aimPose.position;

        if (grip && !m_chuteGripWas[i] && m_hasHeadPose) {
          VrVector3 shoulderRight = m_headPose.position + side * 0.18f - VrVector3 { 0.0f, 0.2f, 0.0f };
          VrVector3 shoulderLeft  = m_headPose.position - side * 0.18f - VrVector3 { 0.0f, 0.2f, 0.0f };
          float gap = std::min(vrLength(at - shoulderRight), vrLength(at - shoulderLeft));

          if (gap < ShoulderReach) {
            m_chuteArmed[i] = true;
            m_chuteArmY[i] = at.y;
            m_chuteArmTime[i] = 0.0f;
            m_backend.applyHaptic(hand, 0.3f, 30'000'000);
          }

          // 14/11 (online: "the parachute does not work for both"; no try of it in the logs): each grip taken when the cord counts
          if (g_cordLogs < 60 && ++g_cordLogs)
            Logger::info(str::format("VR: Parachute: cord: the ", i ? "left" : "right", " grip taken ", int(gap * 100.0f), " cm from the nearest shoulder (",
              gap < ShoulderReach ? "taken: pull it 18 cm down within 1.5 s" : "too far: within 32 cm", ")"));
        }

        if (m_chuteArmed[i]) {
          m_chuteArmTime[i] += dt;

          if (!grip || m_chuteArmTime[i] > PullTime) {
            m_chuteArmed[i] = false;

            if (g_cordLogs < 60 && ++g_cordLogs)
              Logger::info(str::format("VR: Parachute: cord: the ", i ? "left" : "right", " let go, ", int((m_chuteArmY[i] - at.y) * 100.0f), " cm down of 18 in ",
                m_chuteArmTime[i], " s (", !grip ? "the grip let go" : "over 1.5 s", ")"));
          } else if (m_chuteArmY[i] - at.y >= PullLength) {
            m_chuteArmed[i] = false;
            m_backend.applyHaptic(hand, 1.0f, 150'000'000);
            any = true;
          }
        }

        m_chuteGripWas[i] = grip;
      }

      return any;
    };

    // Inside an aircraft or a Titan its scripts place him: no fall of his own
    if (vrAircraftPiloting() || vrTitanModeActive() || m_aircraft.vertibirdCabin()) {
      if (m_chuteState == ChuteOpen && chuteScripts())
        vrNvseRunRefNumbers(g_gravityScript, reinterpret_cast<void*>(object), m_chuteGravity, 0.0f, 0.0f);

      m_chuteState = ChuteIdle;
      m_chuteDownFor = 0.0f;
      setParachuteView(object, false);
      setParachuteAnim(object, 0);
      vrParachuteSet(false, { }, 0.0f, 0.0f);
      setWind(false, false, 0.0f);

      // 09/11 (user: "if it is hit and starts to fall, how do I eject without going to the back and pressing the button?"): the same cord, seated or on foot in it, in
      // the air: out by its door's way, and it opens by itself
      // (the log, 09/11: it never fired: "cabin" is the mod's own, out of the seat. Going down it works at any height, the way out of a crash stuck on the ground too)
      bool crashing = m_aircraft.vertibirdCrashing();
      bool canEject = m_aircraft.kind() == VrAircraft::Kind::Vertibird && !m_aircraft.vertibirdShuttingDown()
        && m_aircraft.vertibirdLanding() != 3 && (crashing || m_aircraft.vertibirdFloor() > EjectFrom * u);

      // 14/11 (online: "the parachute does not work"): when the cord can eject and when not, and why
      {
        static int32_t was = -1;

        if (int32_t(canEject) != was && m_aircraft.kind() == VrAircraft::Kind::Vertibird && g_fallLogs < 60 && ++g_fallLogs) {
          was = int32_t(canEject);
          Logger::info(str::format("VR: Parachute: in the Vertibird the cord ", canEject ? "ejects now" : "does not eject now", " (",
            m_aircraft.vertibirdFloor() / u, " m over the floor, needs ", EjectFrom, "; landing ", m_aircraft.vertibirdLanding(),
            ", shutting down ", m_aircraft.vertibirdShuttingDown() ? 1 : 0, ", crashing ", crashing ? 1 : 0, ")"));
        }
      }

      // 11/11: downed in co-op while flying: out at once (in the air with the parachute)
      bool downed = vrNetTakeDownedEject();

      if (downed)
        Logger::info(str::format("VR: Parachute: downed in co-op while piloting: ", canEject ? "ejected" : "too low to eject, left as it is"));

      if (canEject && (pulled() || downed)) {
        m_aircraft.vertibirdJump(true);
        m_chuteAsking = false;
        return;
      }

      // 16/11 (PvP: dead in the special Vertibird, as in the BT): too low to eject, out by its own way all the same
      // (the door / the jump), so the flight ends before the respawn and the Vertibird can be sent back
      // 17/11: the match over / travelling while he flies it: out by its own way before the travel
      if (vrNvcoopInPvp() && m_aircraft.kind() == VrAircraft::Kind::Vertibird && vrAircraftPiloting() && vrNetTakePvpAircraftExit()) {
        Logger::info("VR: PvP: partida fora de jogo pilotando o Vertibird: saindo pela porta/salto antes da viagem");
        m_aircraft.vertibirdJump(false);
        m_chuteAsking = false;
        return;
      }

      if (downed && vrNvcoopInPvp() && m_aircraft.kind() == VrAircraft::Kind::Vertibird && vrAircraftPiloting()) {
        Logger::info("VR: PvP: morto pilotando o Vertibird baixo demais para ejetar: saindo pela porta/salto antes do renascer");
        m_aircraft.vertibirdJump(false);
        m_chuteAsking = false;
        return;
      }

      // Its hand at the shoulder, gripped: what comes next, in the seat (at the back its things are asked)
      bool asking = canEject && !m_aircraft.vertibirdInterior() && (crashing || m_chuteArmed[0] || m_chuteArmed[1]);

      if (asking)
        showCabinPrompt(crashing ? "Abatido! Grip no ombro e puxe: ejetar" : "Puxe para baixo: ejetar", input, VrHand::Right);

      m_chuteAsking = asking;
      return;
    }

    m_chuteAsking = false;

    // Out of it by the cord: just where he is put back, and it opens
    // 10/11: out of another player's aircraft in the air, as out of ours
    if (m_aircraft.vertibirdTakeEject() || vrNetTakeRideEject()) {
      m_chuteEjectIn = 0.2f;
      m_chuteRayWait = 0.0f;
      Logger::info("VR: Parachute: ejected: it opens by itself");
    }

    // Now and then, how high: a ray down from under his feet
    m_chuteRayWait -= dt;

    if (m_chuteRayWait <= 0.0f && m_weaponHand && (m_chuteState != ChuteIdle || m_chuteSpeed > FallingSpeed || m_chuteEjectIn > 0.0f)) {
      m_chuteRayWait = m_chuteState == ChuteOpen ? 0.05f : 0.2f;
      constexpr float Reach = 12000.0f, Under = 4.0f;
      VrVector3 from = feet - VrVector3 { 0.0f, 0.0f, Under };
      VrVector3 to   = feet - VrVector3 { 0.0f, 0.0f, Reach };
      float fraction = 1.0f;
      m_chuteHeight = m_weaponHand->titanRay(from, to, fraction) ? (Under + fraction * (Reach - Under)) / u : Reach / u;
    }

    bool bNow = input.actions.isPressed(VrAction::Jump);
    bool bPressed = bNow && !m_chuteBWas;
    m_chuteBWas = bNow;

    // The left stick's click, in the air: the other view (it stays so, until the game is closed; the VR page's option is where it starts)
    bool stick = input.actions.isPressed(VrAction::Sneak);

    if (stick && !m_chuteStickWas && m_chuteState != ChuteIdle) {
      vrSetParachuteWantsThird(!vrParachuteWantsThird());
      m_backend.applyHaptic(VrHand::Left, 0.4f, 30'000'000);
    }

    m_chuteStickWas = stick;

    switch (m_chuteState) {
      case ChuteIdle: {
        m_chuteDownFor = m_chuteSpeed > FallingSpeed ? m_chuteDownFor + dt : 0.0f;

        if (m_chuteEjectIn > 0.0f) {
          m_chuteEjectIn -= dt;

          if (m_chuteEjectIn <= 0.0f) {
            m_chuteEjectIn = -1.0f;
            m_chuteState = ChuteFalling;
            m_chuteArmed[0] = m_chuteArmed[1] = false;
          }

          break;
        }

        // 10/11: riding in another player's aircraft our character is kept beside it, falling between: not a fall
        // 14/11 (online: "the parachute does not work for both"): a fall seen but not taken, and why (every 2 s at most)
        {
          static double nextSay = 0.0;
          double now = double(GetTickCount()) / 1000.0;

          if (m_chuteDownFor > FallingFor && (vrNetRiding() || m_chuteHeight <= FallsFrom) && now >= nextSay && g_fallLogs < 60 && ++g_fallLogs) {
            nextSay = now + 2.0;
            Logger::info(str::format("VR: Parachute: a fall not taken: down ", m_chuteSpeed, " m/s for ", m_chuteDownFor, " s, ", m_chuteHeight,
              " m over the ground (needs ", FallsFrom, ")", vrNetRiding() ? ", riding in another player's aircraft" : ""));
          }
        }

        if (vrNetRiding())
          m_chuteDownFor = 0.0f;

        if (m_chuteDownFor > FallingFor && m_chuteHeight > FallsFrom) {
          m_chuteState = ChuteFalling;
          m_chuteArmed[0] = m_chuteArmed[1] = false;
          Logger::info(str::format("VR: Parachute: falling, ", m_chuteHeight, " m over the ground"));
        }

        setWind(false, false, 0.0f);
        break;
      }

      case ChuteFalling: {
        setWind(true, false, m_chuteSpeed);
        showCabinPrompt("Grip no ombro e puxe: abrir o paraquedas. Clique no anal\xF3gico esquerdo: 1\xAA ou 3\xAA pessoa", input, VrHand::Right);

        // By the cord in the aircraft: open at once, whatever he is doing yet
        bool ejected = m_chuteEjectIn < 0.0f;
        m_chuteEjectIn = 0.0f;

        // Down on something, or not falling any more
        if (!ejected && (m_chuteHeight < LandsAt || m_chuteSpeed < 1.0f)) {
          // 14/11: the falling state left with the canopy shut (before: no line)
          if (g_fallLogs < 60 && ++g_fallLogs)
            Logger::info(str::format("VR: Parachute: falling no more, not opened (", m_chuteHeight, " m over the ground, ", m_chuteSpeed, " m/s down)"));

          m_chuteState = ChuteIdle;
          m_chuteDownFor = 0.0f;
          m_chuteRayWait = 0.0f;
          showCabinPrompt(std::string(), input, VrHand::Right);
          setWind(false, false, 0.0f);
          break;
        }

        if ((pulled() || ejected) && chuteScripts()) {
          double gravity = 1.0;
          vrNvseNumber(g_getGravityScript, reinterpret_cast<void*>(object), gravity);
          m_chuteGravity = gravity > 0.01 ? float(gravity) : 1.0f;
          vrNvseRunRefNumbers(g_gravityScript, reinterpret_cast<void*>(object), 0.0f, 0.0f, 0.0f);
          m_chuteState = ChuteOpen;
          m_chuteTime = 0.0f;
          m_chuteFall = std::max(m_chuteSpeed, SinkSpeed);
          m_chuteForward = 0.0f;
          m_chuteSide = 0.0f;
          m_chuteHeading = m_chuteBodyYaw;
          vrTitanSound("chute_pull");
          vrTitanSoundLater("chute_inflate", 0.5f);
          Logger::info(str::format("VR: Parachute: opened at ", m_chuteHeight, " m over the ground, falling at ", m_chuteSpeed, " m/s"));
        }

        break;
      }

      case ChuteOpen: {
        m_chuteTime += dt;
        setWind(false, true, 0.0f);
        showCabinPrompt(m_chuteTime < 6.0f ? std::string("Anal\xF3gicos: guiar e virar   B) Soltar   Clique no esquerdo: 1\xAA ou 3\xAA pessoa") : std::string(), input, VrHand::Right);

        float push = input.hasActions ? input.actions.move.y : 0.0f;
        float sideways = input.hasActions ? input.actions.move.x : 0.0f;
        push = std::abs(push) < 0.15f ? 0.0f : push;
        sideways = std::abs(sideways) < 0.15f ? 0.0f : sideways;
        float wantForward = push >= 0.0f ? GlideSpeed + (GlideFast - GlideSpeed) * push : GlideSpeed + (GlideSpeed - GlideSlow) * push;
        float wantFall    = push >= 0.0f ? SinkSpeed + (SinkFast - SinkSpeed) * push : SinkSpeed + (SinkSpeed - SinkSlow) * push;
        float wantSide    = SideSpeed * sideways;

        // Opening it brakes him hard, then it flies
        float opened = std::min(m_chuteTime / OpensIn, 1.0f);
        float ease = std::min(1.0f, dt * (opened < 1.0f ? 2.4f : 2.0f));
        m_chuteFall    += (wantFall - m_chuteFall) * ease;
        m_chuteForward += (wantForward * opened - m_chuteForward) * ease;
        m_chuteSide    += (wantSide - m_chuteSide) * ease;
        m_chuteHeading += std::remainder(m_chuteBodyYaw - m_chuteHeading, 6.2831853f) * std::min(1.0f, dt * 4.0f);

        float s = std::sin(m_chuteHeading), c = std::cos(m_chuteHeading);
        float vx = s * m_chuteForward + c * m_chuteSide;
        float vy = c * m_chuteForward - s * m_chuteSide;
        // 09/11 (user: "the parachute shakes with the frames"; the eyes follow a settled place, up to 10 cm across and 15 up from where he is: the canopy was on where he is):
        // on what the eyes are on, in the first person; on the model, in the third
        float eyesOver = std::clamp(m_standCamera, 1.2f, 2.1f) * u;
        vrParachuteSet(true, m_chuteViewThird ? m_chuteAt : m_gameCameraPose.position - VrVector3 { 0.0f, 0.0f, eyesOver }, m_chuteHeading, opened * opened * (3.0f - 2.0f * opened));

        bool stopped = m_chuteTime > 1.0f && m_chuteSpeed < 0.6f;
        bool landed = m_chuteHeight < LandsAt || stopped;

        if (bPressed || landed) {
          if (chuteScripts()) {
            vrNvseRunRefNumbers(g_flyScript, reinterpret_cast<void*>(object), 0.0f, 0.0f, 0.0f);
            vrNvseRunRefNumbers(g_gravityScript, reinterpret_cast<void*>(object), m_chuteGravity, 0.0f, 0.0f);
          }

          vrParachuteSet(false, { }, 0.0f, 0.0f);
          showCabinPrompt(std::string(), input, VrHand::Right);
          setWind(false, false, 0.0f);
          m_chuteState = landed ? ChuteIdle : ChuteFalling;
          m_chuteDownFor = 0.0f;
          setParachuteView(object, m_chuteState != ChuteIdle && vrParachuteWantsThird() && !g_pipBoyFirstHeld);
          vrTitanSound(landed ? "chute_land" : "chute_detach");
          Logger::info(landed ? "VR: Parachute: landed" : "VR: Parachute: let go of");
          break;
        }

        if (chuteScripts())
          vrNvseRunRefNumbers(g_flyScript, reinterpret_cast<void*>(object), vx * VelocityUnits, vy * VelocityUnits, -m_chuteFall * VelocityUnits);

        // For the log: what it asks and what it does
        m_chuteLogWait -= dt;

        if (m_chuteLogWait <= 0.0f) {
          m_chuteLogWait = 2.0f;
          Logger::info(str::format("VR: Parachute: ", m_chuteHeight, " m over the ground, falling at ", m_chuteSpeed, " m/s (asked ", m_chuteFall, "), forward ", m_chuteForward));
        }

        break;
      }

      default:
        m_chuteState = ChuteIdle;
        break;
    }

    // As it stands now: the view chosen in the air, the first on the ground; in the third its pose, the mod's own.
    // 13/11: the first while the Pip-Boy is up (g_pipBoyFirstHeld)
    setParachuteView(object, m_chuteState != ChuteIdle && vrParachuteWantsThird() && !g_pipBoyFirstHeld);
    setParachuteAnim(object, !m_chuteViewThird ? 0 : m_chuteState == ChuteOpen ? 2 : m_chuteState == ChuteFalling ? 1 : 0);
  }

}
