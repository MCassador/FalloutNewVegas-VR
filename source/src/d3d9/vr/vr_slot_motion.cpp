#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <mutex>
#include <string>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_game_space.h"
#include "vr_slot_motion.h"
#include "vr_frame_diag.h"   // 08/12 (framediag0812)

// 07/12 (heli0712; the 2212 log, SSW on, frame gen off, the Apache in third person: the user's "mini trepidadas ao virar para o lado"):
// 'VR: Stats fg_motion' (vr_framegen.cpp) only runs with our frame gen. This is the same slot-by-slot measure of the camera each shown
// slot shows, for SSW and the plain path, plus WHY each big step happened:
//   - the display's step against the game world's step (tSim: the game timer's update, XRE moves the aircraft by it) and against our own
//     step (tCam: just after waitFrame; the free flight's turn and the chase camera's heading filter use it): a frame sampled early / late
//     against its slot moves the world unevenly although every slot shows a new frame (the 40-45 ms 'the frame's start and the
//     compositor's wait' frames);
//   - the slot's kind: a repeat, a frame shown at another depth than it was drawn for (SSW depth 1 <-> 2: early / late), frames skipped;
//   - the camera's OWN motion in its own time (the second difference scaled by its own steps): uneven there = the camera / aircraft code
//     (a filter, steps every N frames), not the pacing;
//   - the vehicle's own point the same way, and the camera against the vehicle (the chase camera swinging round it).
// Measure only: nothing shown changes. Format: fnv-re/perf-0512/STATS-FORMATO.md (heli0712).

namespace dxvk {

  int64_t vrGameTimerLastQpc();   // vr_game_timer.cpp (07/12 heli0712)

  namespace {

    constexpr float  UnitsPerMetre = 69.99125f;
    constexpr double JoltPx = 15.0;          // a step this big in a vehicle is written out (about half a degree)
    constexpr uint32_t JoltsPerWindow = 12;

    std::atomic<bool> g_on { true };

    double qpcFreq() {
      static double f = [] { LARGE_INTEGER q; QueryPerformanceFrequency(&q); return double(q.QuadPart); }();
      return f;
    }

    int64_t qpcNowTicks() {
      LARGE_INTEGER q;
      QueryPerformanceCounter(&q);
      return q.QuadPart;
    }

    double wrapPi(double a) {
      while (a > 3.14159265358979) a -= 6.28318530717959;
      while (a < -3.14159265358979) a += 6.28318530717959;
      return a;
    }

    // game thread
    std::mutex g_noteMutex;
    VrSlotCam  g_note;
    bool       g_noteFresh = false;
    int64_t    g_frameStart = 0;
    uint64_t   g_frames = 0;

    // fill thread
    struct Shown {
      bool      valid = false;
      VrSlotCam cam;
      int64_t   at = 0;        // the slot's display time (ns)
      uint32_t  kind = 0;      // 0 a new frame on time, 1 early (drawn for a later time), 2 late, 4 the last one again
      double    offMs = 0.0;   // the slot's display time less the one the frame was drawn for
      uint32_t  depth = 0;
      uint64_t  skipped = 0;
      double    turn = 0.0;    // 08/12 (trep0812): d3d9.vrRideReproject's turn of this slot's picture (radians, game yaw)
    };

    struct Sums {
      uint32_t n = 0;
      double pxSq = 0.0, pxMost = 0.0, cmSq = 0.0, cmMost = 0.0, degSq = 0.0, degMost = 0.0;
      uint32_t ownN = 0;
      double ownPxSq = 0.0, ownPxMost = 0.0;
      uint32_t vehN = 0;
      double vehCmSq = 0.0, vehCmMost = 0.0, vehDegSq = 0.0, vehDegMost = 0.0, relCmSq = 0.0, relCmMost = 0.0, relDegSq = 0.0, relDegMost = 0.0;
      uint32_t errN = 0;
      double simErrSq = 0.0, simErrMost = 0.0, camErrSq = 0.0, camErrMost = 0.0;
      uint32_t rateN = 0;
      double turnSq = 0.0, speedSum = 0.0;
      uint32_t jolts = 0;
      // 08/12 (trep0812): slots the vehicle reprojection turned; in a chase view (the vehicle's point 2 m+ from the camera) the far world's
      // heading step and the vehicle's place on screen, each as shown (the turn in) and as it would be without the turn (the '0' pair)
      uint32_t rpN = 0;
      double rpDegSq = 0.0, rpDegMost = 0.0;
      uint32_t chaseN = 0;
      double farPxSq = 0.0, farPxMost = 0.0, far0PxSq = 0.0, far0PxMost = 0.0, carPxSq = 0.0, carPxMost = 0.0, car0PxSq = 0.0, car0PxMost = 0.0;
    };

    std::mutex  g_mutex;
    Shown       g_p[3];
    Sums        g_sums[3];          // on foot, ground vehicles (1st / 3rd person), aircraft
    uint32_t    g_kinds[5] = { };   // new on time, early, late, (unused), repeat
    uint32_t    g_causes[6] = { };  // repeat, skip, label, spacing, own, other (vehicles)
    uint32_t    g_events = 0;
    int64_t     g_lastEventAt = 0;
    std::string g_eventText;
    double      g_pxPerDeg = 0.0;

    int32_t groupOf(uint32_t bucket) {
      return bucket == 0 ? 0 : bucket <= 2 ? 1 : bucket == 3 ? 2 : -1;
    }

    double ms(int64_t ticks) {
      return double(ticks) * 1000.0 / qpcFreq();
    }

    double len3(const float a[3], const float b[3], const float c[3], double kb) {
      // |(c - b) - (b - a) * kb|
      double x = double(c[0] - b[0]) - double(b[0] - a[0]) * kb;
      double y = double(c[1] - b[1]) - double(b[1] - a[1]) * kb;
      double z = double(c[2] - b[2]) - double(b[2] - a[2]) * kb;
      return std::sqrt(x * x + y * y + z * z);
    }

    double step3(const float a[3], const float b[3]) {
      double x = double(b[0] - a[0]), y = double(b[1] - a[1]), z = double(b[2] - a[2]);
      return std::sqrt(x * x + y * y + z * z);
    }

    double pxOf(double cm, double deg) {
      // (a point 5 m away: the move's angle and the turn's together, in the eye's pixels; as fg_motion)
      return std::hypot(std::atan2(cm * 0.01, 5.0) * 57.29578, deg) * g_pxPerDeg;
    }

  }


  void vrSlotMotionConfigure(bool on) {
    g_on = on;
    Logger::info(str::format("VR: Slot motion (d3d9.vrSlotMotion) ", on ? "ON" : "off", ": with SSW / without our frame gen the camera each shown slot shows,",
      " its step against the game's and our own frame steps, the slot's kind and the camera's own motion ('VR: Stats slot_motion', 'VR: Event slot_jolt'; measure only)"));
  }


  bool vrSlotMotionOn() {
    return g_on.load(std::memory_order_relaxed);
  }


  void vrSlotMotionFrameStart() {
    if (!vrSlotMotionOn())
      return;

    std::lock_guard<std::mutex> lock(g_noteMutex);
    g_frameStart = qpcNowTicks();
    g_frames++;
  }


  void vrSlotMotionNote(uint32_t bucket, const VrGameCameraPose& camera, const VrGameCameraPose* vehicle) {
    if (!vrSlotMotionOn())
      return;

    VrSlotCam c;
    c.valid = std::isfinite(camera.position.x) && std::isfinite(camera.forward.x);
    c.bucket = bucket;
    c.pos[0] = camera.position.x; c.pos[1] = camera.position.y; c.pos[2] = camera.position.z;
    c.yaw = std::atan2(camera.forward.x, camera.forward.y);

    if (vehicle && std::isfinite(vehicle->position.x)) {
      c.hasVehicle = true;
      c.vpos[0] = vehicle->position.x; c.vpos[1] = vehicle->position.y; c.vpos[2] = vehicle->position.z;
      c.vyaw = std::atan2(vehicle->forward.x, vehicle->forward.y);
    }

    c.tSim = vrGameTimerLastQpc();
    std::lock_guard<std::mutex> lock(g_noteMutex);
    c.tCam  = g_frameStart;
    c.frame = g_frames;
    g_note = c;
    g_noteFresh = true;
  }


  VrSlotCam vrSlotMotionTakeNote() {
    std::lock_guard<std::mutex> lock(g_noteMutex);

    if (!g_noteFresh)
      return VrSlotCam();

    g_noteFresh = false;
    return g_note;
  }


  void vrSlotMotionShown(bool fresh, const VrSlotCam& cam, int64_t displayNs, int64_t drawnForNs, uint32_t depth, uint64_t skipped, double pxPerDeg,
                         double rideTurnDeg) {
    if (!vrSlotMotionOn())
      return;

    std::lock_guard<std::mutex> lock(g_mutex);

    if (pxPerDeg > 1.0 && pxPerDeg < 1000.0)
      g_pxPerDeg = pxPerDeg;

    Shown now;

    if (fresh) {
      now.valid   = cam.valid;
      now.cam     = cam;
      now.offMs   = drawnForNs ? double(displayNs - drawnForNs) * 1e-6 : 0.0;
      now.kind    = now.offMs >= 6.9 ? 2 : now.offMs <= -6.9 ? 1 : 0;
      now.depth   = depth;
      now.skipped = skipped;
    } else {
      now = g_p[2];   // (the same camera again)
      now.kind = 4;
      now.offMs = 0.0;
      now.depth = 0;
      now.skipped = 0;
    }

    now.at = displayNs;
    now.turn = std::isfinite(rideTurnDeg) ? rideTurnDeg / 57.29578 : 0.0;   // 08/12 (trep0812)
    g_kinds[now.kind]++;
    g_p[0] = g_p[1];
    g_p[1] = g_p[2];
    g_p[2] = now;
    const Shown& a = g_p[0];
    const Shown& b = g_p[1];

    if (!a.valid || !b.valid || !now.valid || a.cam.bucket != now.cam.bucket || b.cam.bucket != now.cam.bucket)
      return;

    const int32_t g = groupOf(now.cam.bucket);

    if (g < 0)
      return;   // (a menu)

    const double d1 = double(b.at - a.at) * 1e-6, d2 = double(now.at - b.at) * 1e-6;   // the display's steps, ms

    if (d1 < 5.0 || d1 > 60.0 || std::abs(d2 - d1) > 0.25 * d1)
      return;   // (slots not evenly spaced: the runtime's own blip)

    const double s1 = ms(b.cam.tSim - a.cam.tSim), s2 = ms(now.cam.tSim - b.cam.tSim);   // the game world's steps
    const double c1 = ms(b.cam.tCam - a.cam.tCam), c2 = ms(now.cam.tCam - b.cam.tCam);   // our own steps
    const double move1 = step3(a.cam.pos, b.cam.pos), move2 = step3(b.cam.pos, now.cam.pos);

    if (move1 > 6.0 * UnitsPerMetre || move2 > 6.0 * UnitsPerMetre)
      return;   // (a cut, a teleport)

    Sums& s = g_sums[g];
    const double turn1 = wrapPi(double(b.cam.yaw) - double(a.cam.yaw)), turn2 = wrapPi(double(now.cam.yaw) - double(b.cam.yaw));
    const double cm  = len3(a.cam.pos, b.cam.pos, now.cam.pos, 1.0) / UnitsPerMetre * 100.0;
    const double deg = std::abs(turn2 - turn1) * 57.29578;
    const double px  = pxOf(cm, deg);
    s.n++;
    s.pxSq += px * px;    s.pxMost = std::max(s.pxMost, px);
    s.cmSq += cm * cm;    s.cmMost = std::max(s.cmMost, cm);
    s.degSq += deg * deg; s.degMost = std::max(s.degMost, deg);

    // 08/12 (trep0812; the 0003 log: d3d9.vrRideReproject on, the game at ~34 fps on 72 Hz, 40-70 % of the slots repeated): the reprojection
    // turns an old picture round the EYES, the chase camera turns round the VEHICLE. Measured here in a chase view, the turn in and out:
    // the far world's heading step (second difference of the heading the picture is seen from) and the vehicle's bearing on screen
    // (second difference of its direction from the camera less that heading); px at the eye's centre
    double farPx = -1.0, far0Px = -1.0, carPx = -1.0, car0Px = -1.0;

    if (now.turn != 0.0) {
      const double t = std::abs(now.turn) * 57.29578;
      s.rpN++;
      s.rpDegSq += t * t;
      s.rpDegMost = std::max(s.rpDegMost, t);
    }

    if (a.cam.hasVehicle && b.cam.hasVehicle && now.cam.hasVehicle && g_pxPerDeg > 0.0) {
      auto apart = [] (const VrSlotCam& c) { return std::hypot(double(c.vpos[0] - c.pos[0]), double(c.vpos[1] - c.pos[1])); };

      if (apart(a.cam) > 2.0 * UnitsPerMetre && apart(b.cam) > 2.0 * UnitsPerMetre && apart(now.cam) > 2.0 * UnitsPerMetre) {
        auto bearing = [] (const VrSlotCam& c) { return std::atan2(double(c.vpos[0] - c.pos[0]), double(c.vpos[1] - c.pos[1])); };
        auto second = [] (double x0, double x1, double x2) { return std::abs(wrapPi(wrapPi(x2 - x1) - wrapPi(x1 - x0))) * 57.29578; };
        const double y0 = a.cam.yaw, y1 = b.cam.yaw, y2 = now.cam.yaw;
        far0Px = second(y0, y1, y2) * g_pxPerDeg;
        farPx  = second(y0 + a.turn, y1 + b.turn, y2 + now.turn) * g_pxPerDeg;
        car0Px = second(bearing(a.cam) - y0, bearing(b.cam) - y1, bearing(now.cam) - y2) * g_pxPerDeg;
        carPx  = second(bearing(a.cam) - y0 - a.turn, bearing(b.cam) - y1 - b.turn, bearing(now.cam) - y2 - now.turn) * g_pxPerDeg;
        s.chaseN++;
        s.farPxSq += farPx * farPx;    s.farPxMost = std::max(s.farPxMost, farPx);
        s.far0PxSq += far0Px * far0Px; s.far0PxMost = std::max(s.far0PxMost, far0Px);
        s.carPxSq += carPx * carPx;    s.carPxMost = std::max(s.carPxMost, carPx);
        s.car0PxSq += car0Px * car0Px; s.car0PxMost = std::max(s.car0PxMost, car0Px);
      }
    }

    // the world's timing against the display's, step by step (0 = the world moves as the clock does)
    const double simErr = d2 - s2, camErr = d2 - c2;

    if (std::abs(simErr) < 200.0 && std::abs(camErr) < 200.0 && s2 >= 0.0 && c2 >= 0.0) {
      s.errN++;
      s.simErrSq += simErr * simErr; s.simErrMost = std::max(s.simErrMost, std::abs(simErr));
      s.camErrSq += camErr * camErr; s.camErrMost = std::max(s.camErrMost, std::abs(camErr));
    }

    if (now.kind != 4 && d2 > 1.0) {
      s.rateN++;
      const double rate = turn2 * 57.29578 / (d2 * 1e-3);
      s.turnSq += rate * rate;
      s.speedSum += move2 / UnitsPerMetre / (d2 * 1e-3);
    }

    // the camera's own motion in its own time (three different frames, each step over 1 ms): the position by the world's steps, the
    // heading by ours; and the vehicle's point the same way, and the camera against the vehicle
    double ownCm = -1.0, ownDeg = -1.0, ownPx = -1.0, vehCm = -1.0, vehDeg = -1.0, relCm = -1.0, relDeg = -1.0;
    const bool three = a.cam.frame != b.cam.frame && b.cam.frame != now.cam.frame && s1 > 1.0 && s2 > 1.0 && c1 > 1.0 && c2 > 1.0;

    if (three) {
      ownCm  = len3(a.cam.pos, b.cam.pos, now.cam.pos, s2 / s1) / UnitsPerMetre * 100.0;
      ownDeg = std::abs(turn2 - turn1 * (c2 / c1)) * 57.29578;
      ownPx  = pxOf(ownCm, ownDeg);
      s.ownN++;
      s.ownPxSq += ownPx * ownPx;
      s.ownPxMost = std::max(s.ownPxMost, ownPx);

      if (a.cam.hasVehicle && b.cam.hasVehicle && now.cam.hasVehicle) {
        const double vt1 = wrapPi(double(b.cam.vyaw) - double(a.cam.vyaw)), vt2 = wrapPi(double(now.cam.vyaw) - double(b.cam.vyaw));
        vehCm  = len3(a.cam.vpos, b.cam.vpos, now.cam.vpos, s2 / s1) / UnitsPerMetre * 100.0;
        vehDeg = std::abs(vt2 - vt1 * (c2 / c1)) * 57.29578;
        float ra[3], rb[3], rc[3];

        for (int k = 0; k < 3; k++) {
          ra[k] = a.cam.pos[k] - a.cam.vpos[k];
          rb[k] = b.cam.pos[k] - b.cam.vpos[k];
          rc[k] = now.cam.pos[k] - now.cam.vpos[k];
        }

        relCm  = len3(ra, rb, rc, 1.0) / UnitsPerMetre * 100.0;
        relDeg = std::abs(wrapPi(double(now.cam.yaw - now.cam.vyaw) - double(b.cam.yaw - b.cam.vyaw))
                        - wrapPi(double(b.cam.yaw - b.cam.vyaw) - double(a.cam.yaw - a.cam.vyaw))) * 57.29578;
        s.vehN++;
        s.vehCmSq += vehCm * vehCm;     s.vehCmMost = std::max(s.vehCmMost, vehCm);
        s.vehDegSq += vehDeg * vehDeg;  s.vehDegMost = std::max(s.vehDegMost, vehDeg);
        s.relCmSq += relCm * relCm;     s.relCmMost = std::max(s.relCmMost, relCm);
        s.relDegSq += relDeg * relDeg;  s.relDegMost = std::max(s.relDegMost, relDeg);
      }
    }

    if (g == 0 || px < JoltPx)
      return;

    s.jolts++;

    // why: a repeat, frames skipped, a frame shown at another time than drawn for (SSW depth 1 <-> 2), the game's frames sampled unevenly
    // against the slots, the camera's own motion, or none of these
    uint32_t cause = 5;

    if (a.kind == 4 || b.kind == 4 || now.kind == 4)
      cause = 0;
    else if (b.skipped || now.skipped || (now.cam.frame > b.cam.frame + 1) || (b.cam.frame > a.cam.frame + 1))
      cause = 1;
    else if (std::abs(now.offMs - b.offMs) >= 6.9 || std::abs(b.offMs - a.offMs) >= 6.9)
      cause = 2;
    else if (ownPx >= 0.0 && ownPx >= 0.6 * px)
      cause = 4;
    else if (std::abs(s2 - s1) >= 4.0 || std::abs(c2 - c1) >= 4.0)
      cause = 3;

    g_causes[cause]++;

    if (g_events >= JoltsPerWindow || now.at - g_lastEventAt < 300000000)
      return;

    static const char* const Causes[6] = { "repeat", "skip", "label", "spacing", "own", "other" };
    static const char* const Groups[3] = { "on foot", "ground vehicle", "aircraft" };
    static const char* const Kinds[5] = { "on time", "early", "late", "-", "repeat" };
    auto r1 = [] (double x) { return std::round(x * 10.0) / 10.0; };
    auto r2 = [] (double x) { return std::round(x * 100.0) / 100.0; };
    auto slot = [&] (const Shown& c) {
      std::string x = c.kind == 4 ? std::string("repeat") : str::format("real d", c.depth, " ", Kinds[c.kind]);
      if (c.kind == 1 || c.kind == 2) x += str::format(" (", r1(c.offMs), " ms)");
      if (c.skipped) x += str::format(" skipped ", c.skipped);
      return x;
    };

    g_events++;
    vrFrameDiagTrigger("slot_jolt");   // 08/12 (framediag0812): the slots round it written by the frame diagnostics
    g_lastEventAt = now.at;
    g_eventText += str::format("VR: Event slot_jolt: ", Groups[g], now.cam.bucket == 2 ? " 3rd person" : now.cam.bucket == 1 ? " 1st person" : "",
      " ", r1(px), " px (", r1(cm), " cm, ", r2(deg), " deg) cause=", Causes[cause],
      " | own motion ", ownPx >= 0.0 ? str::format(r1(ownPx), " px (", r1(ownCm), " cm, ", r2(ownDeg), " deg)") : std::string("-"),
      "; the vehicle's own ", vehCm >= 0.0 ? str::format(r1(vehCm), " cm ", r2(vehDeg), " deg") : std::string("-"),
      "; camera vs vehicle ", relCm >= 0.0 ? str::format(r1(relCm), " cm ", r2(relDeg), " deg") : std::string("-"),
      " | slots: ", slot(a), " -> ", slot(b), " -> ", slot(now),
      " | display steps ", r1(d1), " / ", r1(d2), " ms, game steps ", r1(s1), " / ", r1(s2), " ms, our steps ", r1(c1), " / ", r1(c2),
      " ms, moves ", r1(move1 / UnitsPerMetre * 100.0), " / ", r1(move2 / UnitsPerMetre * 100.0), " cm, turns ", r2(turn1 * 57.29578), " / ", r2(turn2 * 57.29578), " deg",
      // 08/12 (trep0812): the vehicle reprojection's turn of each slot's picture, and in a chase view the far world / the vehicle on screen
      " | reprojected ", r2(a.turn * 57.29578), " / ", r2(b.turn * 57.29578), " / ", r2(now.turn * 57.29578), " deg",
      farPx >= 0.0 ? str::format("; chase: far world ", r1(farPx), " px (without the turn ", r1(far0Px), "), the vehicle on screen ", r1(carPx),
        " px (without the turn ", r1(car0Px), ")") : std::string(), "\n");
  }


  std::string vrSlotMotionStatsTake(const char* mode) {
    std::string s, events;
    {
      std::lock_guard<std::mutex> lock(g_mutex);
      uint32_t slots = 0;

      for (uint32_t k = 0; k < 5; k++)
        slots += g_kinds[k];

      if (!slots)
        return std::string();

      static const char* const Names[3] = { "foot", "ground", "air" };
      auto num = [] (double x) { return std::round(x * 100.0) / 100.0; };
      auto rms = [] (double sq, uint32_t n) { return n ? std::sqrt(sq / double(n)) : 0.0; };
      s = str::format(" mode=", mode, " slots=", slots, " fresh=", g_kinds[0], " early=", g_kinds[1], " late=", g_kinds[2], " repeat=", g_kinds[4],
        " px_per_deg=", num(g_pxPerDeg));
      std::string tail;   // 08/12 (trep0812): the keys added at the line's END

      for (uint32_t g = 0; g < 3; g++) {
        const Sums& k = g_sums[g];
        const char* n = Names[g];
        tail += str::format(" ", n, "_rp_n=", k.rpN, " ", n, "_rp_deg=", num(rms(k.rpDegSq, k.rpN)), " ", n, "_rp_deg_max=", num(k.rpDegMost),
          " ", n, "_chase_n=", k.chaseN, " ", n, "_far_px=", num(rms(k.farPxSq, k.chaseN)), " ", n, "_far_px_max=", num(k.farPxMost),
          " ", n, "_far0_px=", num(rms(k.far0PxSq, k.chaseN)), " ", n, "_far0_px_max=", num(k.far0PxMost),
          " ", n, "_car_px=", num(rms(k.carPxSq, k.chaseN)), " ", n, "_car_px_max=", num(k.carPxMost),
          " ", n, "_car0_px=", num(rms(k.car0PxSq, k.chaseN)), " ", n, "_car0_px_max=", num(k.car0PxMost));
        s += str::format(" ", n, "_n=", k.n, " ", n, "_px=", num(rms(k.pxSq, k.n)), " ", n, "_px_max=", num(k.pxMost),
          " ", n, "_cm=", num(rms(k.cmSq, k.n)), " ", n, "_cm_max=", num(k.cmMost), " ", n, "_deg=", num(rms(k.degSq, k.n)), " ", n, "_deg_max=", num(k.degMost),
          " ", n, "_own_px=", num(rms(k.ownPxSq, k.ownN)), " ", n, "_own_px_max=", num(k.ownPxMost),
          " ", n, "_veh_cm=", num(rms(k.vehCmSq, k.vehN)), " ", n, "_veh_cm_max=", num(k.vehCmMost), " ", n, "_veh_deg=", num(rms(k.vehDegSq, k.vehN)),
          " ", n, "_veh_deg_max=", num(k.vehDegMost), " ", n, "_rel_cm=", num(rms(k.relCmSq, k.vehN)), " ", n, "_rel_cm_max=", num(k.relCmMost),
          " ", n, "_rel_deg=", num(rms(k.relDegSq, k.vehN)), " ", n, "_rel_deg_max=", num(k.relDegMost),
          " ", n, "_sim_err_ms=", num(rms(k.simErrSq, k.errN)), " ", n, "_sim_err_ms_max=", num(k.simErrMost),
          " ", n, "_cam_err_ms=", num(rms(k.camErrSq, k.errN)), " ", n, "_cam_err_ms_max=", num(k.camErrMost),
          " ", n, "_turn_dps=", num(rms(k.turnSq, k.rateN)), " ", n, "_speed_ms=", num(k.rateN ? k.speedSum / double(k.rateN) : 0.0),
          " ", n, "_jolts=", k.jolts);
        g_sums[g] = Sums();
      }

      s += str::format(" jolt_repeat=", g_causes[0], " jolt_skip=", g_causes[1], " jolt_label=", g_causes[2], " jolt_spacing=", g_causes[3],
        " jolt_own=", g_causes[4], " jolt_other=", g_causes[5], " jolt_events=", g_events);
      s += tail;

      for (uint32_t k = 0; k < 5; k++)
        g_kinds[k] = 0;
      for (uint32_t k = 0; k < 6; k++)
        g_causes[k] = 0;

      g_events = 0;
      events.swap(g_eventText);
    }

    // (the window's jolts, each its own line, before the window's line; outside the lock)
    size_t from = 0;

    while (from < events.size()) {
      size_t to = events.find('\n', from);
      if (to == std::string::npos) to = events.size();
      if (to > from) Logger::info(events.substr(from, to - from));
      from = to + 1;
    }

    return s;
  }

}
