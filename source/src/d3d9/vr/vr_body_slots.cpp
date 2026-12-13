#include <windows.h>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_power_armor.h"
#include "vr_body_slots.h"
#include "vr_holsters8.h"
#include "vr_math.h"
#include "vr_module_path.h"

namespace dxvk {

  // 13/11: MODWVR 1.1.4's adjustable places and purple balls; see the header

  namespace {

    VrBodySlotSettings g_settings;
    VrVector3          g_offsets[VrBodySlotCount] = { };
    float              g_radius[VrBodySlotCount]  = { };
    bool               g_off[VrBodySlotCount]     = { };
    bool               g_never = false;
    bool               g_loaded = false;
    uint32_t           g_logs   = 0;

    struct Ball {
      VrSlotBall ball;
      bool       moving = false;
      bool       keep   = false;
      std::chrono::steady_clock::time_point at = { };
    };

    Ball g_balls[VrBodySlotCount];

    constexpr uint32_t MaxLogs = 120;

    std::wstring filePath() {
      std::wstring directory = vrModuleDirectory();
      return directory.empty() ? directory : directory + L"fnvvr\\body_slots.ini";
    }

    void load() {
      if (g_loaded)
        return;

      g_loaded = true;

      if (!g_settings.useSaved) {
        Logger::info("VR: Body slots: the saved places are not used (d3d9.vrBodySlotUseSaved = False): FNVVR's places");
        return;
      }

      std::wstring path = filePath();
      FILE* file = path.empty() ? nullptr : _wfopen(path.c_str(), L"r");

      if (!file) {
        Logger::info("VR: Body slots: no fnvvr\\body_slots.ini: every place is FNVVR's own");
        return;
      }

      char line[256];
      std::string section;
      uint32_t read = 0;

      while (std::fgets(line, sizeof(line), file)) {
        std::string text = line;

        while (!text.empty() && (text.back() == '\n' || text.back() == '\r' || text.back() == ' '))
          text.pop_back();

        if (text.empty() || text[0] == ';')
          continue;

        if (text[0] == '[') {
          section = text;
          continue;
        }

        char name[32] = { };
        float f = 0.0f, r = 0.0f, u = 0.0f;
        int32_t slot = -1;

        if (section == "[SavedOff]") {
          const std::string n = text;
          int32_t which = n == "left" ? int32_t(VrBodySlot::LeftHip) : n == "right" ? int32_t(VrBodySlot::RightHip) : n == "neck" ? int32_t(VrBodySlot::Neck)
                        : n == "pouch" ? int32_t(VrBodySlot::Pouch) : -1;

          if (which >= 0) {
            g_off[which] = true;
            read++;
          }

          continue;
        }

        if (section == "[SavedRadius]" && std::sscanf(text.c_str(), "%31s %f", name, &f) == 2 && std::isfinite(f)) {
          const std::string n = name;
          int32_t which = n == "left" ? int32_t(VrBodySlot::LeftHip) : n == "right" ? int32_t(VrBodySlot::RightHip) : n == "neck" ? int32_t(VrBodySlot::Neck)
                        : n == "pouch" ? int32_t(VrBodySlot::Pouch) : n == "pipboy" ? int32_t(VrBodySlot::PipBoyHeld) : -1;

          if (which >= 0) {
            g_radius[which] = std::fmax(0.05f, std::fmin(0.45f, f));
            read++;
          }

          continue;
        }

        if (section == "[SavedHips]" && std::sscanf(text.c_str(), "%31s %f %f %f", name, &f, &r, &u) == 4)
          slot = std::string(name) == "left" ? int32_t(VrBodySlot::LeftHip) : std::string(name) == "right" ? int32_t(VrBodySlot::RightHip) : -1;
        else if (section == "[SavedNeck]" && std::sscanf(text.c_str(), "%f %f %f", &f, &r, &u) == 3)
          slot = int32_t(VrBodySlot::Neck);
        else if (section == "[SavedPouch]" && std::sscanf(text.c_str(), "%f %f %f", &f, &r, &u) == 3)
          slot = int32_t(VrBodySlot::Pouch);
        else if (section == "[SavedPipBoyHeld]" && std::sscanf(text.c_str(), "%f %f %f", &f, &r, &u) == 3)
          slot = int32_t(VrBodySlot::PipBoyHeld);

        // At most a metre from FNVVR's place
        if (slot >= 0 && std::isfinite(f) && std::isfinite(r) && std::isfinite(u)
         && std::fabs(f) <= 1.0f && std::fabs(r) <= 1.0f && std::fabs(u) <= 1.0f) {
          g_offsets[slot] = { f, r, u };
          read++;
          Logger::info(str::format("VR: Body slots: the ", vrBodySlotName(VrBodySlot(slot)), " is ", int32_t(f * 100.0f), " cm forward, ",
            int32_t(r * 100.0f), " cm right, ", int32_t(u * 100.0f), " cm up from FNVVR's place (saved)"));
        }
      }

      std::fclose(file);
      Logger::info(str::format("VR: Body slots: ", read, " saved place(s) read from fnvvr\\body_slots.ini"));
    }

    bool save() {
      std::wstring path = filePath();

      if (path.empty())
        return false;

      CreateDirectoryW((vrModuleDirectory() + L"fnvvr").c_str(), nullptr);
      FILE* file = _wfopen(path.c_str(), L"w");

      if (!file)
        return false;

      const VrVector3* o = g_offsets;
      std::fprintf(file, "; FNVVR: where the places worn on the body are, set in the game (MODWVR 1.1.4's gesture):\n");
      std::fprintf(file, "; press what takes from the place in its zone, hold it there 3 s, carry it and let go.\n");
      std::fprintf(file, "; forward, to the right, up: metres FROM FNVVR'S OWN PLACE, on the body's heading. Delete a section (or this file) for FNVVR's place.\n");
      std::fprintf(file, "[SavedHips]\nleft %.4f %.4f %.4f\nright %.4f %.4f %.4f\n", o[0].x, o[0].y, o[0].z, o[1].x, o[1].y, o[1].z);
      std::fprintf(file, "[SavedNeck]\n%.4f %.4f %.4f\n", o[2].x, o[2].y, o[2].z);
      std::fprintf(file, "[SavedPouch]\n%.4f %.4f %.4f\n", o[3].x, o[3].y, o[3].z);
      std::fprintf(file, "[SavedPipBoyHeld]\n%.4f %.4f %.4f\n", o[4].x, o[4].y, o[4].z);
      std::fprintf(file, "; places switched off in the VR menu (Lugares do corpo): no ball, no zone, no hold. Delete a line to switch it on.\n[SavedOff]\n");

      {
        const char* offNames[4] = { "left", "right", "neck", "pouch" };
        const uint32_t offWhich[4] = { uint32_t(VrBodySlot::LeftHip), uint32_t(VrBodySlot::RightHip), uint32_t(VrBodySlot::Neck), uint32_t(VrBodySlot::Pouch) };

        for (uint32_t k = 0; k < 4; k++) {
          if (g_off[offWhich[k]])
            std::fprintf(file, "%s\n", offNames[k]);
        }
      }

      std::fprintf(file, "; radius (m) of each place, resized in the game: carry it (hold 3 s) and press the other hand's grip, moving it nearer or farther. Delete the section for the default reach.\n[SavedRadius]\n");
      const char* names[5] = { "left", "right", "neck", "pouch", "pipboy" };
      const uint32_t which[5] = { uint32_t(VrBodySlot::LeftHip), uint32_t(VrBodySlot::RightHip), uint32_t(VrBodySlot::Neck), uint32_t(VrBodySlot::Pouch), uint32_t(VrBodySlot::PipBoyHeld) };

      for (uint32_t k = 0; k < 5; k++) {
        if (g_radius[which[k]] > 0.0f)
          std::fprintf(file, "%s %.4f\n", names[k], g_radius[which[k]]);
      }

      bool ok = std::ferror(file) == 0;
      std::fclose(file);
      return ok;
    }

  }


  const char* vrBodySlotName(VrBodySlot slot) {
    switch (slot) {
      case VrBodySlot::LeftHip:  return "left hip";
      case VrBodySlot::RightHip: return "right hip";
      case VrBodySlot::Neck:     return "stim at the neck";
      case VrBodySlot::Pouch:    return "ammo pouch";
      case VrBodySlot::PipBoyHeld: return "held Pip-Boy's rest";
      case VrBodySlot::Holster1: return "holster 1";
      case VrBodySlot::Holster2: return "holster 2";
      case VrBodySlot::Holster3: return "holster 3";
      case VrBodySlot::Holster4: return "holster 4";
      case VrBodySlot::Holster5: return "holster 5";
      case VrBodySlot::Holster6: return "holster 6";
      case VrBodySlot::Holster7: return "holster 7";
      case VrBodySlot::Holster8: return "holster 8";
    }

    return "?";
  }


  void vrSetBodySlotSettings(const VrBodySlotSettings& settings) {
    g_settings = settings;
  }


  const VrBodySlotSettings& vrBodySlotSettings() {
    return g_settings;
  }


  VrVector3 vrBodySlotOffset(VrBodySlot slot) {
    load();
    return uint32_t(slot) < VrBodySlotCount ? g_offsets[uint32_t(slot)] : VrVector3 { };
  }


  void vrSetBodySlotOffset(VrBodySlot slot, const VrVector3& offset, const char* by) {
    load();

    if (uint32_t(slot) >= VrBodySlotCount || !std::isfinite(offset.x) || !std::isfinite(offset.y) || !std::isfinite(offset.z))
      return;

    VrVector3 was = g_offsets[uint32_t(slot)];
    VrVector3 now = { std::fmax(-1.0f, std::fmin(1.0f, offset.x)), std::fmax(-1.0f, std::fmin(1.0f, offset.y)),
                      std::fmax(-1.0f, std::fmin(1.0f, offset.z)) };
    g_offsets[uint32_t(slot)] = now;
    bool saved = save();

    Logger::info(str::format("VR: Body slots: the ", vrBodySlotName(slot), " moved by the ", by, " hand to ", int32_t(now.x * 100.0f), " cm forward, ",
      int32_t(now.y * 100.0f), " cm right, ", int32_t(now.z * 100.0f), " cm up from FNVVR's place (was ", int32_t(was.x * 100.0f), " ",
      int32_t(was.y * 100.0f), " ", int32_t(was.z * 100.0f), "; ", int32_t(vrLength(now - was) * 100.0f), " cm moved), ",
      saved ? "saved to fnvvr\\body_slots.ini" : "NOT saved (fnvvr\\body_slots.ini could not be written): only until the game is closed"));
  }


  namespace {
    // 18/11: the stim at the neck and the ammunition pouch moved into the holsters' standard (fnvvr\holsters8.ini [FnvvrBodySlots]): once they have a record there,
    // their radius and on / off are that file's (vr_holsters8.h); -1 for the other places
    int32_t extraOf(VrBodySlot slot) {
      int32_t e = slot == VrBodySlot::Neck ? 0 : slot == VrBodySlot::Pouch ? 1 : -1;
      return e >= 0 && vrHolsters8ExtraOwned(uint32_t(e)) ? e : -1;
    }
  }


  float vrBodySlotRadius(VrBodySlot slot, float fallback) {
    load();

    if (int32_t e = extraOf(slot); e >= 0)
      return vrHolsters8ExtraRadius(uint32_t(e));

    return uint32_t(slot) < VrBodySlotCount && g_radius[uint32_t(slot)] > 0.0f ? g_radius[uint32_t(slot)] : fallback;
  }


  bool vrBodySlotOn(VrBodySlot slot) {
    load();

    if (int32_t e = extraOf(slot); e >= 0)
      return vrHolsters8ExtraOn(uint32_t(e));

    return uint32_t(slot) >= VrBodySlotCount || !g_off[uint32_t(slot)];
  }


  void vrSetBodySlotOn(VrBodySlot slot, bool on) {
    load();

    if (int32_t e = extraOf(slot); e >= 0) {
      vrSetHolsters8ExtraOn(uint32_t(e), on);
      return;
    }

    if (uint32_t(slot) >= VrBodySlotCount || g_off[uint32_t(slot)] == !on)
      return;

    g_off[uint32_t(slot)] = !on;
    bool saved = save();
    Logger::info(str::format("VR: Body slots: the ", vrBodySlotName(slot), on ? " switched on" : " switched off", " in the VR menu (no ball, no zone, no hold while off)",
      saved ? "; saved" : "; NOT saved"));
  }


  float vrBodySlotReach(VrBodySlot slot, float fallback) {
    return vrBodySlotOn(slot) ? vrBodySlotRadius(slot, fallback) : 0.0f;
  }


  void vrSetSlotBallsNever(bool never) {
    g_never = never;
  }


  VrSlotResizeEvent vrSlotResizeStep(VrSlotResize& st, VrBodySlot slot, float fallback, bool carried, bool otherHeld, bool otherRise, float distance) {
    uint32_t s = uint32_t(slot);

    if (s >= VrBodySlotCount || !g_settings.adjust)
      return VrSlotResizeEvent::None;

    if (!carried || (st.active && !otherHeld)) {
      bool was = st.active;
      st = VrSlotResize();

      if (was) {
        bool saved = extraOf(slot) >= 0 ? vrHolsters8ExtraSave() : save();
        Logger::info(str::format("VR: Body slots: the ", vrBodySlotName(slot), " resized to ", int32_t(vrBodySlotRadius(slot, fallback) * 100.0f + 0.5f), " cm round",
          saved ? " (saved to fnvvr\body_slots.ini)" : " (NOT saved)"));
        return VrSlotResizeEvent::Ended;
      }

      return VrSlotResizeEvent::None;
    }

    if (!st.active) {
      if (otherRise && distance > 0.02f) {
        st.active = true;
        st.d0     = distance;
        st.r0     = vrBodySlotRadius(slot, fallback);
        st.step   = int32_t(st.r0 * 100.0f);
        Logger::info(str::format("VR: Body slots: the ", vrBodySlotName(slot), " is resized by the other hand (", int32_t(distance * 100.0f), " cm apart, ",
          int32_t(st.r0 * 100.0f + 0.5f), " cm round)"));
        return VrSlotResizeEvent::Started;
      }

      return VrSlotResizeEvent::None;
    }

    float radius = std::fmax(0.05f, std::fmin(0.45f, st.r0 * distance / std::fmax(st.d0, 0.02f)));

    if (int32_t e = extraOf(slot); e >= 0)
      vrSetHolsters8ExtraRadius(uint32_t(e), radius);
    else
      g_radius[s] = radius;

    int32_t step = int32_t(radius * 100.0f);

    if (step != st.step) {
      st.step = step;
      return VrSlotResizeEvent::Tick;
    }

    return VrSlotResizeEvent::None;
  }


  VrSlotHoldEvent vrSlotHoldStep(VrSlotHold& hold, bool rise, bool held, int32_t nearSlot, float distance, float radius, float dt) {
    if (!g_settings.adjust) {
      hold = VrSlotHold();
      return VrSlotHoldEvent::None;
    }

    if (hold.slot < 0) {
      if (rise && held && nearSlot >= 0) {
        hold.slot  = nearSlot;
        hold.timer = 0.0f;
        hold.armed = false;
        return VrSlotHoldEvent::Started;
      }

      return VrSlotHoldEvent::None;
    }

    if (held) {
      if (hold.armed)
        return VrSlotHoldEvent::None;

      // MODWVR 0x10200835: out of the zone before 3 s, nothing
      if (!(distance <= radius)) {
        hold = VrSlotHold();
        return VrSlotHoldEvent::Cancelled;
      }

      hold.timer += std::fmax(dt, 0.0f);

      if (hold.timer >= g_settings.holdSeconds) {
        hold.armed = true;
        return VrSlotHoldEvent::Armed;
      }

      return VrSlotHoldEvent::None;
    }

    bool armed = hold.armed;
    hold.slot  = armed ? hold.slot : -1;

    if (armed)
      return VrSlotHoldEvent::Placed;   // the caller places hold.slot, then resets the hold

    hold = VrSlotHold();
    return VrSlotHoldEvent::Cancelled;
  }


  void vrLogSlotHold(VrSlotHoldEvent event, VrBodySlot slot, const char* hand) {
    if (event == VrSlotHoldEvent::None || event == VrSlotHoldEvent::Placed || g_logs >= MaxLogs)
      return;

    g_logs++;
    const char* what = event == VrSlotHoldEvent::Started ? "pressed in its zone: hold it there to move it"
                     : event == VrSlotHoldEvent::Armed   ? "held long enough: it follows the hand until let go (purple balls on)"
                     : "let go or left its zone first: not moved";
    Logger::info(str::format("VR: Body slots: the ", vrBodySlotName(slot), ", ", hand, " hand: ", what,
      event == VrSlotHoldEvent::Started ? str::format(" ", g_settings.holdSeconds, " s") : std::string()));
  }


  namespace {
    bool g_ballsPerEye = true;
    bool g_ballsDiag   = true;
  }


  void vrSetSlotBallOptions(bool perEye, bool diag) {
    g_ballsPerEye = perEye;
    g_ballsDiag   = diag;
    Logger::info(str::format("VR: Body slots: the balls placed again before each eye ", perEye ? "on" : "off (d3d9.vrSlotBallsPerEye = False)",
      "; the placement log ", diag ? "on" : "off (d3d9.vrSlotBallsDiag = False)"));
  }


  bool vrSlotBallsPerEye() {
    return g_ballsPerEye;
  }


  bool vrSlotBallsDiag() {
    return g_ballsDiag;
  }


  void vrSetSlotBall(VrBodySlot slot, const VrVector3& gameAt, float radius, bool moving, bool keep) {
    if (uint32_t(slot) >= VrBodySlotCount)
      return;

    // A place switched off (reach 0) has no ball: not one that is drawn nor one that counts as moving
    if (!(radius > 0.0f)) {
      g_balls[uint32_t(slot)] = Ball();
      return;
    }

    Ball& b = g_balls[uint32_t(slot)];
    b.ball.at     = gameAt;
    b.ball.radius = radius;
    b.ball.show   = true;
    b.moving      = moving;
    b.keep        = keep;
    b.at          = std::chrono::steady_clock::now();
  }


  void vrSlotBalls(VrSlotBall (&balls)[VrBodySlotCount]) {
    auto now = std::chrono::steady_clock::now();
    bool moving = false;

    for (Ball& b : g_balls) {
      bool fresh = b.ball.show && std::chrono::duration<float>(now - b.at).count() < 0.5f;
      moving = moving || (fresh && b.moving);
    }

    for (uint32_t i = 0; i < VrBodySlotCount; i++) {
      Ball& b = g_balls[i];
      bool fresh = b.ball.show && std::chrono::duration<float>(now - b.at).count() < 0.5f;
      balls[i] = b.ball;
      // 18/11: no spheres in the power armour's third person (the holsters still work there)
      balls[i].show = g_settings.balls && !g_never && fresh && (moving || b.keep) && !vrPowerArmorThirdActive();
    }
  }

}
