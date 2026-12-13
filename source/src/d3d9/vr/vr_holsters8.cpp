#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <set>
#include <string>
#include <vector>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_body_slots.h"
#include "vr_game_addresses.h"
#include "vr_game_hotkeys.h"
#include "vr_game_memory.h"
#include "vr_holsters8.h"
#include "vr_hitch_probe.h"
#include "vr_math.h"
#include "vr_module_path.h"
#include "vr_nvse.h"
#include "vr_offhand.h"
#include "vr_options_menu.h"
#include "vr_vis_holsters.h"

namespace dxvk {

  // 14/11: MODWVR 1.1.5's eight numbered holsters and its hold A / X; the
  // exact reading is fnv-re/modwvr-exato-coldres-8.md. The numbers below are MODWVR's (addresses of DLL e14567bc1c7d)

  namespace {

    bool g_holsters = true;
    bool g_holdUse  = true;

    struct Slot {
      float f = 0.0f, r = 0.0f, u = 0.0f, radius = 0.065f;
      bool  on = true;
      // 17/11 (MODWVR 1.1.6): the bone it follows (-1 none: the body-heading frame above) and its place in that bone's own axes (metres)
      int8_t    anchor = -1;
      VrVector3 local  = { };
      // 17/11 (MODWVR 1.1.6 fn 0x102225d0): a bone-anchored holster's place THIS frame in the body frame (forward, right, up from the eye), what the zones and the spheres read
      bool      wv = false;
      float     wf = 0.0f, wr = 0.0f, wu = 0.0f;
    };

    Slot     g_slot[VrHolsterCount];
    bool     g_show    = false;
    // 14/11 (VR menu "Esferas roxas": Só ao mexer / Sempre / Nunca): never shown; the slots the menu switched whose gestures are dropped next frame
    bool     g_hide    = false;
    uint32_t g_clearMask = 0;
    uint64_t g_changed = 0;
    bool     g_loaded  = false;

    // 18/11 (user: the holster editor's preview is not where the holsters sit in the game): fnvvr\holsters8-body.json, the body as drawn for the editor's
    // "Carregar corpo do jogo": wanted (the joints are taken meanwhile), the delay still to start at the next update, when it is due, why; the body seen once
    volatile bool        g_exportWanted = false;
    volatile bool        g_exportArm    = false;
    volatile uint32_t    g_exportDelay  = 0;
    uint64_t             g_exportAt     = 0;
    const char* volatile g_exportWhy    = "";
    bool                 g_bodySeen     = false;

    // 18/11 (user: the stim and the ammunition pouch in the holsters' standard): [FnvvrBodySlots] stim= / ammo= (vr_holsters8.h)
    struct Extra {
      bool      known  = false;     // a record (read or made): its radius / on are these
      int8_t    anchor = -1;        // -1: FNVVR's own place
      VrVector3 local  = { };
      float     radius = 0.1f;
      bool      on     = true;
      bool      wv     = false;     // its place this frame, as a holster's (body frame from the eye, eased)
      float     wf = 0.0f, wr = 0.0f, wu = 0.0f;
      bool      reported = false;   // its system's place (tracking, from the head then), radius, on
      VrVector3 reportRel = { };
      float     reportRadius = 0.1f;
      bool      reportOn = true;
      uint64_t  reportAt = 0;
    };

    constexpr const char* ExtraKeys[VrHolsterExtraCount]  = { "stim", "ammo" };
    // 19/11 (user: "the magazine is not held on the bone: jumping or crouching it comes into my view"): the pouch (and the spare magazine drawn there) never above
    // this far under the eyes (m, tracking), as FNVVR's own place is 28 cm under them; the chest bone it rides on leans with the game's jump / sneak animation and a
    // place far up its axis swings up to the face
    constexpr float PouchBelowEyes = 0.25f;

    // 19/11: the proof in the log: the pouch's height from the eyes as its bone gives it (before the limit), its chest's lean, the frames limited, over 5 s
    struct PouchWatch {
      float    window = 0.0f, low = 1e9f, high = -1e9f, tiltLow = 1e9f, tiltHigh = -1e9f;
      uint32_t frames = 0, limited = 0, lines = 0;
    };
    PouchWatch g_pouchWatch;
    constexpr const char* ExtraNames[VrHolsterExtraCount] = { "stim at the neck", "ammunition pouch" };
    Extra     g_extra[VrHolsterExtraCount];
    // The holsters' frame and the bones of the last update, from the eye (for the extras' free functions)
    VrVector3 g_frameFwd = { 0.0f, 0.0f, -1.0f }, g_frameRgt = { 1.0f, 0.0f, 0.0f };
    bool      g_bonesKnown = false;
    VrHolsters8Input::Anchor g_boneSnap[10];   // .at = from the eye
    // 30/11 (diagnostic): the pouch's place from its bone before the ease (the frame's forward, right, up) and its bone from the eye
    VrVector3 g_pouchRaw, g_pouchBone;
    uint64_t  g_lastNow = 0, g_bodySeenAt = 0;

    // 0x1021cb10: two rows of four in front of the body (forward 0.25 m; right -0.225 -0.075 0.075 0.225; up -0.35 then
    // -0.50; radius 0.065 m)
    constexpr float DefaultForward = 0.25f;
    constexpr float DefaultRight[4] = { -0.225f, -0.075f, 0.075f, 0.225f };
    constexpr float DefaultUpTop    = -0.35f;
    constexpr float DefaultUpLow    = -0.50f;
    constexpr float DefaultRadius   = 0.065f;
    // 0x10a5f0ec / 0x10a5f0f0: the radius's limits
    constexpr float MinRadius       = 0.05f;
    constexpr float MaxRadius       = 0.45f;
    // 0x1021f5d0's margin round a holster for a grip to take it (0.02), 0x1021b0eb: the hand out of it for the pull (0.04),
    // 0x1021b13d: the hold that arms a move (3 s), 0x108ad718: the other hand's least distance to start a resize (0.02)
    constexpr float PressMargin     = 0.02f;
    constexpr float PullMargin      = 0.04f;
    constexpr float HoldSeconds     = 3.0f;
    constexpr float ResizeLeast     = 0.02f;
    // The pulse of the frame's time (0x1021aa2c: the frame never counts more than 0.1 s)
    constexpr float MaxFrame        = 0.1f;
    // Hold A / X (0x106c1f1e: a held button's gesture counts a second)
    constexpr float UseSeconds      = 1.0f;
    // The "shown for a while after a change" (0x1021eada: 3000 ms)
    constexpr uint64_t ShownMs      = 3000;
    constexpr uint64_t EquipWaitMs  = 2500;
    constexpr uint64_t KeysEveryMs  = 1000;

    void setDefault(uint32_t i) {
      g_slot[i].f      = DefaultForward;
      g_slot[i].r      = DefaultRight[i % 4];
      g_slot[i].u      = i < 4 ? DefaultUpTop : DefaultUpLow;
      g_slot[i].radius = DefaultRadius;
    }

    std::wstring filePath() {
      std::wstring directory = vrModuleDirectory();
      return directory.empty() ? directory : directory + L"fnvvr\\holsters8.ini";
    }

    // 17/11 (MODWVR 1.1.6's bone-anchored holsters; the format is MODWVR.state's [SavedSlots] / [SavedSlotsOn], read exactly: the MODWVR holster
    // editor's FORMAT.md): "N=slot forward right up radius" (metres from the eye, the body's heading), "N=bone slot anchor x y z" (metres in the bone's own axes), "N=on a b c d e f g h",
    // "N=show n". Our old unprefixed lines are read too (and rewritten in this format); lines and sections that are not ours are kept
    constexpr const char* AnchorNames[10] = { "pelvis", "chest", "left_thigh", "right_thigh", "left_shin", "right_shin", "left_upper_arm", "right_upper_arm", "left_forearm", "right_forearm" };

    int anchorIdOf(const std::string& name) {
      for (int i = 0; i < 10; i++) {
        if (name == AnchorNames[i])
          return i;
      }

      return -1;
    }

    std::vector<std::string> g_lines;   // the file as read, without line ends

    std::string trimmed(const std::string& text) {
      size_t a = text.find_first_not_of(" \t\r\n");
      size_t b = text.find_last_not_of(" \t\r\n");
      return a == std::string::npos ? std::string() : text.substr(a, b - a + 1);
    }

    std::string lowered(std::string text) {
      std::transform(text.begin(), text.end(), text.begin(), [] (unsigned char c) { return char(std::tolower(c)); });
      return text;
    }

    // "[Name]" -> "name", else empty
    std::string headerOf(const std::string& line) {
      std::string t = trimmed(line);

      if (t.size() < 3 || t[0] != '[')
        return std::string();

      size_t close = t.find(']');
      return close == std::string::npos ? std::string() : lowered(trimmed(t.substr(1, close - 1)));
    }

    // "N = value" (N digits): the key and the value without a trailing ; comment; false for any other line
    bool numberedOf(const std::string& line, int& key, std::string& value) {
      std::string t = trimmed(line);
      size_t i = 0;

      while (i < t.size() && std::isdigit(static_cast<unsigned char>(t[i])))
        i++;

      if (!i || i > 9)
        return false;

      size_t equals = t.find_first_not_of(" \t", i);

      if (equals == std::string::npos || t[equals] != '=')
        return false;

      key = std::atoi(t.substr(0, i).c_str());
      value = t.substr(equals + 1);
      size_t comment = value.find_first_of(";#");

      if (comment != std::string::npos)
        value = value.substr(0, comment);

      value = trimmed(value);
      return true;
    }

    std::vector<std::string> tokens(const std::string& text) {
      std::vector<std::string> out;
      size_t i = 0;

      while (i < text.size()) {
        while (i < text.size() && (text[i] == ' ' || text[i] == '\t'))
          i++;

        size_t start = i;

        while (i < text.size() && text[i] != ' ' && text[i] != '\t')
          i++;

        if (i > start)
          out.push_back(text.substr(start, i - start));
      }

      return out;
    }

    bool numberOf(const std::string& text, float& out) {
      char* end = nullptr;
      double v = std::strtod(text.c_str(), &end);

      if (!end || *end || !std::isfinite(v) || std::fabs(v) > 100.0)
        return false;

      out = float(v);
      return true;
    }

    uint32_t g_places = 0, g_bones = 0;
    bool     g_ballKnown = false;
    uint32_t g_ballMode = 0;

    // A position record: slot forward right up radius
    bool readPosition(const std::vector<std::string>& t) {
      float v[5] = { };

      if (t.size() != 5)
        return false;

      for (int i = 0; i < 5; i++) {
        if (!numberOf(t[i], v[i]))
          return false;
      }

      int n = int(v[0]);

      if (n < 1 || n > 8 || float(n) != v[0] || std::fabs(v[1]) > 1.5f || std::fabs(v[2]) > 1.5f || std::fabs(v[3]) > 1.5f)
        return false;

      Slot& s = g_slot[n - 1];
      s.f = v[1];
      s.r = v[2];
      s.u = v[3];
      s.radius = std::clamp(v[4], MinRadius, MaxRadius);
      g_places++;
      return true;
    }

    // A bone record: bone slot anchor x y z
    bool readBone(const std::vector<std::string>& t) {
      if (t.size() != 6 || t[0] != "bone")
        return false;

      float slot = 0.0f, l[3] = { };
      int anchor = anchorIdOf(t[2]);

      if (!numberOf(t[1], slot) || slot < 1.0f || slot > 8.0f || float(int(slot)) != slot || anchor < 0)
        return false;

      for (int i = 0; i < 3; i++) {
        if (!numberOf(t[3 + i], l[i]) || std::fabs(l[i]) > 3.0f)
          return false;
      }

      Slot& s = g_slot[int(slot) - 1];
      s.anchor = int8_t(anchor);
      s.local  = { l[0], l[1], l[2] };
      g_bones++;
      return true;
    }

    bool readOn(const std::vector<std::string>& t) {
      if (t.size() != 9 || t[0] != "on")
        return false;

      float v[8] = { };

      for (int i = 0; i < 8; i++) {
        if (!numberOf(t[1 + i], v[i]))
          return false;
      }

      for (uint32_t i = 0; i < VrHolsterCount; i++)
        g_slot[i].on = v[i] != 0.0f;

      return true;
    }

    // The values of the extension section [FnvvrHolsters] (ours: the spheres' mode, 0 only when moved, 1 always, 2 never)
    void readExtension(const std::string& line) {
      std::string t = trimmed(line);
      size_t equals = t.find('=');

      if (equals == std::string::npos)
        return;

      std::string key = lowered(trimmed(t.substr(0, equals)));
      int value = std::atoi(trimmed(t.substr(equals + 1)).c_str());

      if (key == "balls" && value >= 0 && value <= 2) {
        g_ballKnown = true;
        g_ballMode  = uint32_t(value);
      }
    }

    // 18/11: [FnvvrBodySlots] "stim=bone anchor x y z radius on" / "stim=auto x y z radius on" (and ammo=); the key, or -1 for a line that is not one of ours
    int extraOfLine(const std::string& line, std::string* value = nullptr) {
      std::string t = trimmed(line);
      size_t equals = t.find('=');

      if (equals == std::string::npos)
        return -1;

      std::string key = lowered(trimmed(t.substr(0, equals)));

      for (int e = 0; e < int(VrHolsterExtraCount); e++) {
        if (key == ExtraKeys[e]) {
          if (value)
            *value = trimmed(t.substr(equals + 1));

          return e;
        }
      }

      return -1;
    }

    bool readBodySlot(const std::string& line) {
      std::string value;
      int e = extraOfLine(line, &value);

      if (e < 0)
        return false;

      std::vector<std::string> t = tokens(value);
      bool bone = !t.empty() && t[0] == "bone";
      size_t at = bone ? 2 : 1;

      if (t.size() != at + 5 || (!bone && t[0] != "auto"))
        return false;

      int anchor = bone ? anchorIdOf(t[1]) : -1;
      float v[5] = { };

      if (bone && anchor < 0)
        return false;

      for (int i = 0; i < 5; i++) {
        if (!numberOf(t[at + i], v[i]))
          return false;
      }

      if (std::fabs(v[0]) > 3.0f || std::fabs(v[1]) > 3.0f || std::fabs(v[2]) > 3.0f)
        return false;

      Extra& x = g_extra[e];
      x.known  = true;
      x.anchor = int8_t(anchor);
      x.local  = bone ? VrVector3 { v[0], v[1], v[2] } : VrVector3 { };
      x.radius = std::clamp(v[3], MinRadius, MaxRadius);
      x.on     = v[4] != 0.0f;
      x.wv     = false;
      Logger::info(str::format("VR: Holsters: the ", ExtraNames[e], " read from [FnvvrBodySlots]: ", bone ? AnchorNames[anchor] : "FNVVR's own place", bone ? str::format(" ",
        int32_t(v[0] * 100.0f), " ", int32_t(v[1] * 100.0f), " ", int32_t(v[2] * 100.0f), " cm in its axes") : std::string(), ", ", int32_t(x.radius * 100.0f + 0.5f), " cm round, ",
        x.on ? "on" : "off"));
      return true;
    }

    std::string formatFloat(float v) {
      char text[32];
      std::snprintf(text, sizeof(text), "%.4f", v);
      return text;
    }

    bool save() {
      std::wstring path = filePath();

      if (path.empty())
        return false;

      CreateDirectoryW((vrModuleDirectory() + L"fnvvr").c_str(), nullptr);

      // Our records, as MODWVR.state has them
      std::vector<std::string> places, flags, extension;

      for (uint32_t i = 0; i < VrHolsterCount; i++)
        places.push_back(std::to_string(i + 1) + " " + formatFloat(g_slot[i].f) + " " + formatFloat(g_slot[i].r) + " " + formatFloat(g_slot[i].u) + " " + formatFloat(g_slot[i].radius));

      for (uint32_t i = 0; i < VrHolsterCount; i++) {
        if (g_slot[i].anchor >= 0 && g_slot[i].anchor < 10)
          places.push_back("bone " + std::to_string(i + 1) + " " + AnchorNames[g_slot[i].anchor] + " " + formatFloat(g_slot[i].local.x) + " " + formatFloat(g_slot[i].local.y) + " " + formatFloat(g_slot[i].local.z));
      }

      {
        std::string on = "on";

        for (uint32_t i = 0; i < VrHolsterCount; i++)
          on += g_slot[i].on ? " 1" : " 0";

        flags.push_back(on);
        flags.push_back(std::string("show ") + (g_show && !g_hide ? "1" : "0"));
      }

      extension.push_back(std::string("Balls=") + (g_hide ? "2" : g_show ? "1" : "0"));

      // 18/11: the stim and the pouch, only once they have a record
      std::vector<std::string> bodySlots;
      bool anyExtra = false;

      for (uint32_t e = 0; e < VrHolsterExtraCount; e++) {
        const Extra& x = g_extra[e];

        if (!x.known)
          continue;

        anyExtra = true;
        bool bone = x.anchor >= 0 && x.anchor < 10;
        bodySlots.push_back(std::string(ExtraKeys[e]) + "=" + (bone ? std::string("bone ") + AnchorNames[x.anchor] : std::string("auto")) + " "
          + formatFloat(bone ? x.local.x : 0.0f) + " " + formatFloat(bone ? x.local.y : 0.0f) + " " + formatFloat(bone ? x.local.z : 0.0f) + " "
          + formatFloat(x.radius) + (x.on ? " 1" : " 0"));
      }

      // The file as it was, our records of the two sections replaced where they were (old unprefixed ones too), the rest kept; sections not there are added
      std::vector<std::string> out;
      std::string section;
      bool seenSlots = false, seenOn = false, seenExtension = false, seenBodySlots = false;
      std::vector<std::string>* mine = nullptr;
      std::set<int> keysUsed;
      std::vector<size_t> insertAt;   // where each of our section's records go

      // First pass: the numbered keys the kept records use, per section
      auto flush = [&] (const std::string& name, const std::vector<std::string>& records, std::vector<std::string>& dest, const std::set<int>& used, bool numbered) {
        int key = 1;

        for (const std::string& r : records) {
          if (numbered) {
            while (used.count(key))
              key++;

            dest.push_back(std::to_string(key) + "=" + r);
            key++;
          } else {
            dest.push_back(r);
          }
        }

        (void)name;
      };

      // Keys kept in each managed section
      std::set<int> slotKeys, onKeys;

      {
        std::string sec;

        for (const std::string& line : g_lines) {
          std::string h = headerOf(line);

          if (!h.empty()) {
            sec = h;
            continue;
          }

          int key = 0;
          std::string value;

          if (numberedOf(line, key, value)) {
            std::vector<std::string> t = tokens(value);
            bool managed = false;

            if (sec == "savedslots")
              managed = (!t.empty() && (t[0] == "bone" || std::isdigit(static_cast<unsigned char>(t[0][0])))) && (t.size() == 5 || (t.size() == 6 && t[0] == "bone"));
            else if (sec == "savedslotson")
              managed = !t.empty() && (t[0] == "on" || t[0] == "show");

            if (!managed && (sec == "savedslots" || sec == "savedslotson"))
              (sec == "savedslots" ? slotKeys : onKeys).insert(key);
          }
        }
      }

      auto emit = [&] (const std::string& name) {
        if (name == "savedslots") {
          std::vector<std::string> block;
          flush(name, places, block, slotKeys, true);
          out.insert(out.end(), block.begin(), block.end());
        } else if (name == "savedslotson") {
          std::vector<std::string> block;
          flush(name, flags, block, onKeys, true);
          out.insert(out.end(), block.begin(), block.end());
        } else if (name == "fnvvrholsters") {
          std::vector<std::string> block;
          flush(name, extension, block, std::set<int>(), false);
          out.insert(out.end(), block.begin(), block.end());
        } else if (name == "fnvvrbodyslots") {
          out.insert(out.end(), bodySlots.begin(), bodySlots.end());
        }
      };

      auto closeSection = [&] {
        if (section == "savedslots" || section == "savedslotson" || section == "fnvvrholsters" || section == "fnvvrbodyslots")
          emit(section);
      };

      for (const std::string& line : g_lines) {
        std::string h = headerOf(line);

        if (!h.empty()) {
          closeSection();
          section = h;
          seenSlots     = seenSlots || h == "savedslots";
          seenOn        = seenOn || h == "savedslotson";
          seenExtension = seenExtension || h == "fnvvrholsters";
          seenBodySlots = seenBodySlots || h == "fnvvrbodyslots";
          out.push_back(line);
          continue;
        }

        if (section == "savedslots" || section == "savedslotson") {
          int key = 0;
          std::string value;
          std::vector<std::string> t;
          bool numbered = numberedOf(line, key, value);

          // Old unprefixed records of ours are ours too (dropped, rewritten above)
          std::string plain = trimmed(line);

          if (!numbered && !plain.empty() && plain[0] != ';' && plain[0] != '#')
            continue;

          if (numbered) {
            t = tokens(value);

            if (section == "savedslots" && !t.empty() && (t[0] == "bone" ? t.size() == 6 : (std::isdigit(static_cast<unsigned char>(t[0][0])) && t.size() == 5)))
              continue;

            if (section == "savedslotson" && !t.empty() && (t[0] == "on" || t[0] == "show"))
              continue;
          }
        } else if (section == "fnvvrholsters") {
          std::string t = lowered(trimmed(line));

          if (t.rfind("balls", 0) == 0)
            continue;
        } else if (section == "fnvvrbodyslots") {
          // ours (stim= / ammo=) rewritten above, anything else kept
          if (extraOfLine(line) >= 0)
            continue;
        }

        out.push_back(line);
      }

      closeSection();

      if (!seenSlots) {
        out.push_back("; Where each numbered holster is (MODWVR.state's format, so the MODWVR holster editor opens this file): set in the game (grip at it, hold 3 s, carry it, let go) or in the editor.");
        out.push_back("; N=slot forward right up radius (metres from the eye, the way the body faces); N=bone slot anchor x y z (metres in that bone's own axes; anchors: pelvis chest left_thigh right_thigh");
        out.push_back("; left_shin right_shin left_upper_arm right_upper_arm left_forearm right_forearm); a holster with no bone record is in front of the body by its position record.");
        out.push_back("[SavedSlots]");
        emit("savedslots");
      }

      if (!seenOn) {
        out.push_back("; Which numbered holsters are on (1) or off (0), 1 to 8; show: the spheres always shown.");
        out.push_back("[SavedSlotsOn]");
        emit("savedslotson");
      }

      if (!seenExtension) {
        out.push_back("; FNVVR's own: Balls = the purple spheres' mode (0 only when something is moved, 1 always, 2 never).");
        out.push_back("[FnvvrHolsters]");
        emit("fnvvrholsters");
      }

      if (!seenBodySlots && anyExtra) {
        out.push_back("; FNVVR's own (18/11): the stim at the neck and the ammunition pouch, as the holsters: key=bone anchor x y z radius on (x y z: metres of the body in that bone's");
        out.push_back("; own axes, the anchors of the bone records above), or key=auto 0 0 0 radius on (FNVVR's own place, moved by fnvvr/body_slots.ini). Set in the game (hold 3 s, carry, let go) or in the editor.");
        out.push_back("[FnvvrBodySlots]");
        emit("fnvvrbodyslots");
      }

      FILE* file = _wfopen(path.c_str(), L"w");

      if (!file)
        return false;

      for (const std::string& line : out)
        std::fprintf(file, "%s\n", line.c_str());

      bool ok = std::ferror(file) == 0;
      std::fclose(file);
      g_lines = out;
      (void)mine;
      (void)insertAt;
      (void)keysUsed;

      // 18/11: the editor's copy of the body and the holsters' places follows the file
      if (ok)
        vrHolsters8RequestBodyExport("the holsters saved", 0);

      return ok;
    }

    void load() {
      if (g_loaded)
        return;

      g_loaded = true;
      // 18/11: fnvvr\holsters8-body.json once the body is drawn
      vrHolsters8RequestBodyExport("the holsters loaded", 0);

      for (uint32_t i = 0; i < VrHolsterCount; i++)
        setDefault(i);

      std::wstring path = filePath();
      FILE* file = path.empty() ? nullptr : _wfopen(path.c_str(), L"r");

      if (!file) {
        Logger::info("VR: Holsters: no fnvvr\\holsters8.ini: the eight holsters are at MODWVR's places");
        return;
      }

      char line[512];
      std::string section;
      g_lines.clear();

      while (std::fgets(line, sizeof(line), file)) {
        std::string text = line;

        while (!text.empty() && (text.back() == '\n' || text.back() == '\r'))
          text.pop_back();

        g_lines.push_back(text);
      }

      std::fclose(file);
      bool oldShow = false;
      int showValue = -1;

      for (const std::string& text : g_lines) {
        std::string h = headerOf(text);

        if (!h.empty()) {
          section = h;
          continue;
        }

        std::string plain = trimmed(text);

        if (plain.empty() || plain[0] == ';' || plain[0] == '#')
          continue;

        int key = 0;
        std::string value;
        bool numbered = numberedOf(text, key, value);
        std::vector<std::string> t = tokens(numbered ? value : plain);

        if (section == "savedslots") {
          if (!t.empty() && t[0] == "bone")
            readBone(t);
          else
            readPosition(t);
        } else if (section == "savedslotson") {
          if (!t.empty() && t[0] == "on") {
            readOn(t);
          } else if (t.size() == 2 && t[0] == "show") {
            float v = 0.0f;

            if (numberOf(t[1], v)) {
              showValue = int(v);
              oldShow = !numbered;
            }
          }
        } else if (section == "fnvvrholsters") {
          readExtension(text);
        } else if (section == "fnvvrbodyslots") {
          readBodySlot(text);
        }
      }

      // The spheres: our own mode if the file has it, else MODWVR's show (an old file's show 2 was "never")
      if (g_ballKnown) {
        g_hide = g_ballMode == 2;
        g_show = g_ballMode == 1;
      } else if (showValue >= 0) {
        g_hide = showValue >= 2 && oldShow;
        g_show = showValue == 1;
      }

      vrSetSlotBallsNever(g_hide);
      Logger::info(str::format("VR: Holsters: ", g_places, " saved place(s) and ", g_bones, " bone anchor(s) read from fnvvr\\holsters8.ini (MODWVR.state's format; spheres ",
        g_show ? "always shown" : "shown when used", ")"));

      for (uint32_t e = 0; e < VrHolsterExtraCount; e++) {
        if (!g_extra[e].known)
          Logger::info(str::format("VR: Holsters: the ", ExtraNames[e], " has no [FnvvrBodySlots] record: it stays at FNVVR's place until the body has been drawn 5 s, then it is ",
            "bound to the nearest torso / leg bone where it is and saved (the reason it waits is logged)"));
      }
    }

    // 18/11 (the stim / pouch move and holsters8-body.json never happened, and the log said nothing): why each waits, logged when the reason changes and once a minute while it
    // lasts; 0 the stim, 1 the pouch, 2 holsters8-body.json; a null reason: done, forgotten
    void waitLog(int which, const char* why, uint64_t now) {
      static std::string last[3];
      static uint64_t at[3] = { };

      if (which < 0 || which > 2)
        return;

      if (!why) {
        last[which].clear();
        return;
      }

      if (last[which] == why && now - at[which] < 60000)
        return;

      last[which] = why;
      at[which] = now;
      static const char* const What[3] = { "the stim at the neck stays at FNVVR's place (not moved into fnvvr\\holsters8.ini [FnvvrBodySlots] yet)",
        "the ammunition pouch stays at FNVVR's place (not moved into fnvvr\\holsters8.ini [FnvvrBodySlots] yet)", "fnvvr\\holsters8-body.json not written yet" };
      Logger::info(str::format("VR: Holsters: ", What[which], ": ", why));
    }

    // 18/11: the stim / the pouch bound to the nearest torso or leg bone (0..5: pelvis, chest, thighs, shins; never an arm, it would swing with the hand) where \p rel is
    // (tracking metres from the eye, as the bones' snapshot); x y z in the body's metres as the holsters' bone records; saved
    bool bindExtra(uint32_t e, const VrVector3& rel, float radius, bool on, const char* why) {
      if (e >= VrHolsterExtraCount || !g_bonesKnown)
        return false;

      int best = -1;
      float nearest = 1e9f;

      for (int a = 0; a < 6; a++) {
        if (!g_boneSnap[a].known)
          continue;

        float d = vrLength(rel - g_boneSnap[a].at);

        if (d < nearest) {
          nearest = d;
          best = a;
        }
      }

      if (best < 0 || nearest > 1.0f)
        return false;

      const VrHolsters8Input::Anchor& b = g_boneSnap[best];
      VrVector3 d = (rel - b.at) * (1.0f / std::max(b.metre, 0.1f));
      Extra& x = g_extra[e];
      x.known  = true;
      x.anchor = int8_t(best);
      x.local  = { vrDot(d, b.axis[0]), vrDot(d, b.axis[1]), vrDot(d, b.axis[2]) };
      x.radius = std::clamp(radius, MinRadius, MaxRadius);
      x.on     = on;
      x.wv     = false;
      bool saved = save();
      Logger::info(str::format("VR: Holsters: the ", ExtraNames[e], " ", why, ": bound to the ", AnchorNames[best], " (", int32_t(nearest * 100.0f), " cm away): ",
        int32_t(x.local.x * 100.0f), " ", int32_t(x.local.y * 100.0f), " ", int32_t(x.local.z * 100.0f), " cm in its own axes (body metres), ", int32_t(x.radius * 100.0f + 0.5f),
        " cm round, ", x.on ? "on" : "off", saved ? "; saved to fnvvr\\holsters8.ini [FnvvrBodySlots]" : "; NOT saved"));
      return true;
    }

    // 18/11: each holsters' update: the bones from the eye for the extras, their migration (no record yet: bound where they are once the body was drawn 5 s), their places
    void updateExtras(uint64_t now, float dt, const VrHolsters8Input::Anchor (&anchor)[10], const VrVector3& eye, const VrVector3& fwd, const VrVector3& rgt) {
      g_frameFwd   = fwd;
      g_frameRgt   = rgt;
      g_lastNow    = now;
      g_bonesKnown = false;

      for (int a = 0; a < 10; a++) {
        g_boneSnap[a] = anchor[a];

        if (anchor[a].known) {
          g_boneSnap[a].at = anchor[a].at - eye;
          g_bonesKnown = true;
        }
      }

      if (anchor[0].known && anchor[1].known)
        g_bodySeenAt = g_bodySeenAt ? g_bodySeenAt : std::max<uint64_t>(now, 1);
      else
        g_bodySeenAt = 0;

      const float ease = 1.0f - std::exp(-dt / 0.25f);

      for (uint32_t e = 0; e < VrHolsterExtraCount; e++) {
        Extra& x = g_extra[e];

        if (!x.known) {
          const char* why = !x.reported ? "its own system has not placed it yet (the stim: in game with the head tracked; the pouch: in game with both controllers on)"
            : !g_bodySeenAt ? "the body is not drawn (no pelvis / chest bone: the body off, not posed, or a load)"
            : now - g_bodySeenAt < 5000 ? "waiting for the body to be drawn 5 s (its size settles)"
            : now - x.reportAt >= 1000 ? "its own system stopped placing it (the pouch: both controllers on and in game)" : nullptr;

          if (!why && !bindExtra(e, x.reportRel, x.reportRadius, x.reportOn, "moved into the holsters' standard where it is today (no [FnvvrBodySlots] record yet)"))
            why = "no torso / leg bone within 1 m of it";

          waitLog(int(e), why, now);
        }

        if (!x.known || x.anchor < 0 || x.anchor >= 10 || !anchor[x.anchor].known) {
          x.wv = false;
          continue;
        }

        const VrHolsters8Input::Anchor& a = anchor[x.anchor];
        VrVector3 world = a.at + (a.axis[0] * x.local.x + a.axis[1] * x.local.y + a.axis[2] * x.local.z) * std::max(a.metre, 0.1f);
        VrVector3 dv = world - eye;

        // 19/11: the pouch never comes up into the view (PouchBelowEyes); logged as proof
        if (e == 1) {
          PouchWatch& w = g_pouchWatch;
          float tilt = std::acos(std::clamp(a.axis[0].y, -1.0f, 1.0f)) * 57.29578f;
          w.low      = std::min(w.low, dv.y);
          w.high     = std::max(w.high, dv.y);
          w.tiltLow  = std::min(w.tiltLow, tilt);
          w.tiltHigh = std::max(w.tiltHigh, tilt);
          w.frames++;

          if (dv.y > -PouchBelowEyes) {
            dv.y = -PouchBelowEyes;
            w.limited++;
          }

          w.window += std::max(dt, 0.0f);

          if (w.window >= 5.0f) {
            if ((w.limited || w.high - w.low > 0.08f) && w.lines < 300) {
              w.lines++;
              Logger::info(str::format("VR: Holsters: the ammunition pouch over 5 s, from its bone (", AnchorNames[x.anchor], " ", int32_t(x.local.x * 100.0f), " ", int32_t(x.local.y * 100.0f), " ",
                int32_t(x.local.z * 100.0f), " cm): ", int32_t(-w.high * 100.0f), " to ", int32_t(-w.low * 100.0f), " cm under the eyes, the bone's axis X ", int32_t(w.tiltLow), " to ",
                int32_t(w.tiltHigh), " degrees from upright; ", w.limited, " of ", w.frames, " frames held at ", int32_t(PouchBelowEyes * 100.0f), " cm under the eyes (it and the spare magazine)"));
            }

            w = PouchWatch { 0.0f, 1e9f, -1e9f, 1e9f, -1e9f, 0, 0, w.lines };
          }
        }

        float f = std::clamp(vrDot(dv, fwd), -1.5f, 1.5f);
        float r = std::clamp(vrDot(dv, rgt), -1.5f, 1.5f);
        float u = std::clamp(dv.y, -1.5f, 1.5f);

        if (e == 1) {
          g_pouchRaw  = { f, r, u };
          g_pouchBone = a.at - eye;
        }

        if (!x.wv || dt <= 0.0f) {
          x.wf = f;
          x.wr = r;
          x.wu = u;
          x.wv = true;
        } else {
          x.wf += (f - x.wf) * ease;
          x.wr += (r - x.wr) * ease;
          x.wu += (u - x.wu) * ease;
        }
      }
    }

    // 18/11: no body frame this update (holsters off, a menu, a vehicle): the extras are at FNVVR's own places
    void dropExtras(uint64_t now, const char* why) {
      g_bonesKnown = false;
      g_bodySeenAt = 0;

      for (uint32_t e = 0; e < VrHolsterExtraCount; e++) {
        g_extra[e].wv = false;

        if (!g_extra[e].known)
          waitLog(int(e), why, now);
      }

      if (g_exportWanted)
        waitLog(2, why, now);
    }

    bool gripHeld(const VrHolsters8Input& in, uint32_t hand) {
      return in.tracked[hand] && in.grip[hand];
    }

    bool lowerHas(const std::string& text, const char* word) {
      std::string lower = text;
      std::transform(lower.begin(), lower.end(), lower.begin(), [] (unsigned char c) { return char(std::tolower(c)); });
      return lower.find(word) != std::string::npos;
    }

    // The player's health and its whole, for the Stimpak's refusal (as the stab at the neck does)
    bool healthFull() {
      using GetAvIntFn = int (__fastcall*)(uintptr_t owner, void* unused, uint32_t index);
      void* player = *reinterpret_cast<void* const*>(VrGame::Player);

      if (!player)
        return false;

      uintptr_t values = reinterpret_cast<uintptr_t>(player) + VrGame::ActorValueOwnerBase;
      uintptr_t table  = *reinterpret_cast<const uintptr_t*>(values);
      int health = reinterpret_cast<GetAvIntFn>(*reinterpret_cast<const uintptr_t*>(table + VrGame::AvOwnerIntSlot))(values, nullptr, VrGame::AvHealth);
      int whole  = reinterpret_cast<GetAvIntFn>(*reinterpret_cast<const uintptr_t*>(table + VrGame::AvOwnerPermanentIntSlot))(values, nullptr, VrGame::AvHealth);
      return health == whole;
    }

  }


  void vrHolsters8Configure(bool holsters, bool holdUse) {
    g_holsters = holsters;
    g_holdUse  = holdUse;
    Logger::info(str::format("VR: Holsters: MODWVR 1.1.5's eight numbered holsters ", holsters ? "on" : "off (d3d9.vrHolsters8 = False)",
      "; hold A / X to use what is pulled out of them ", holdUse ? "on" : "off (d3d9.vrHoldUseItems = False)"));
  }


  bool vrHolsters8Enabled() {
    return g_holsters;
  }


  namespace {
    bool g_bodyYaw = true;
  }


  void vrSetHolsters8BodyYaw(bool on) {
    g_bodyYaw = on;
    Logger::info(on ? "VR: Holsters: the frame of the holsters and their spheres is the body's heading, kept every frame (d3d9.vrHolsters8BodyYaw); before: the head's yaw except 2 s after a grip press"
                    : "VR: Holsters: the frame of the holsters is the head's yaw except 2 s after a grip press (d3d9.vrHolsters8BodyYaw = False)");
  }


  bool vrHolsters8BodyYaw() {
    return g_bodyYaw;
  }


  // 14/11 (user: "I still can't delete / turn off the spheres I don't want"): the VR menu's rows (Coldres): each holster on / off, and the
  // spheres' mode, saved in holsters8.ini as the wheel does
  bool vrHolsters8On(uint32_t slot) {
    load();
    return slot < VrHolsterCount && g_slot[slot].on;
  }


  void vrSetHolsters8On(uint32_t slot, bool on) {
    load();

    if (slot >= VrHolsterCount || g_slot[slot].on == on)
      return;

    g_slot[slot].on = on;
    setDefault(slot);
    g_clearMask |= 1u << slot;
    g_changed = GetTickCount64();
    bool saved = save();
    Logger::info(str::format("VR: Holsters: holster ", slot + 1, on ? " switched on" : " switched off", " in the VR menu (no ball, no zone, no pull while off)",
      saved ? "; saved" : "; NOT saved"));
  }


  uint32_t vrHolsters8BallMode() {
    load();
    return g_hide ? 2u : g_show ? 1u : 0u;
  }


  void vrSetHolsters8BallMode(uint32_t mode) {
    load();
    bool hide = mode >= 2, show = mode == 1;

    if (hide == g_hide && show == g_show)
      return;

    g_hide = hide;
    g_show = show;
    vrSetSlotBallsNever(hide);
    g_changed = GetTickCount64();
    bool saved = save();
    Logger::info(str::format("VR: Holsters: the purple spheres ", hide ? "never shown" : show ? "always shown" : "shown only when something moves", " (VR menu)", saved ? "; saved" : "; NOT saved"));
  }


  bool vrHoldUseEnabled() {
    return g_holdUse;
  }


  // The keys cache: the game's hotkey items, read every second (and on a press), for the names, the draws and the uses
  namespace {

    std::array<VrHotKeyItem, VrGame::HotKeySlotCount> g_keys;
    uint64_t g_keysAt = 0;

    // 18/11 (the log 18/11 18:04: "gaze, holster, wheel and weapon hand" +8 / +16 ms about once a second, in menus too, the
    // inventory carrying 1897 against 100 in the logs without it): VrGameHotKeys::read calls the game's GetHotKeyItem
    // once a slot, which copies the whole inventory each time. The read is now made only when the inventory's
    // fingerprint changed (or the cache was cleared, g_keysAt = 0): the same items, read when they may differ
    uint32_t g_keysPrint = 0;
    bool     g_keysPrintKnown = false;
    uint32_t g_keysReads = 0, g_keysSkips = 0, g_keysSlowLogs = 0, g_keysEntries = 0;
    double   g_keysReadMs = 0.0, g_keysReadMax = 0.0, g_keysPrintMs = 0.0, g_keysPrintMax = 0.0;
    uint64_t g_keysStatsAt = 0;

    void refreshKeys(uint64_t now, bool force) {
      if (force || !g_keysAt || now - g_keysAt >= KeysEveryMs) {
        auto t0 = std::chrono::steady_clock::now();
        uint32_t print = 0, entries = 0;
        bool printKnown = VrGameHotKeys::fingerprint(print, entries);
        auto t1 = std::chrono::steady_clock::now();
        double printMs = std::chrono::duration<double, std::milli>(t1 - t0).count();
        g_keysPrintMs += printMs;
        g_keysPrintMax = std::max(g_keysPrintMax, printMs);
        g_keysEntries = entries;

        if (g_keysAt && printKnown && g_keysPrintKnown && print == g_keysPrint) {
          g_keysSkips++;
          g_keysAt = now ? now : 1;
        } else {
          vrHitchMark("holsters: the inventory's fingerprint");
          VrGameHotKeys::read(g_keys);
          vrHitchMark("holsters: the game's hotkeys read (GetHotKeyItem a slot)");
          double readMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t1).count();
          g_keysPrint = print;
          g_keysPrintKnown = printKnown;
          g_keysAt = now ? now : 1;
          g_keysReads++;
          g_keysReadMs += readMs;
          g_keysReadMax = std::max(g_keysReadMax, readMs);

          if (readMs >= 2.0 && g_keysSlowLogs < 30) {
            g_keysSlowLogs++;
            Logger::info(str::format("VR: Holsters: the game's hotkeys read in ", int(readMs * 100.0 + 0.5) / 100.0, " ms (", entries, " inventory changes; the fingerprint ",
              int(printMs * 1000.0 + 0.5) / 1000.0, " ms, ", printKnown ? "taken" : "NOT taken", ")"));
          }
        }

        if (!g_keysStatsAt)
          g_keysStatsAt = now;

        if (now - g_keysStatsAt >= 60000) {
          uint32_t calls = g_keysReads + g_keysSkips;
          Logger::info(str::format("VR: Holsters: the hotkeys in 60 s: ", g_keysReads, " read(s) (average ", g_keysReads ? int(g_keysReadMs / g_keysReads * 100.0 + 0.5) / 100.0 : 0.0,
            " ms, the longest ", int(g_keysReadMax * 100.0 + 0.5) / 100.0, " ms), ", g_keysSkips, " skipped (the inventory unchanged); the fingerprint of ", g_keysEntries,
            " inventory changes average ", calls ? int(g_keysPrintMs / calls * 1000.0 + 0.5) / 1000.0 : 0.0, " ms, the longest ", int(g_keysPrintMax * 1000.0 + 0.5) / 1000.0, " ms"));
          g_keysStatsAt = now;
          g_keysReads = g_keysSkips = 0;
          g_keysReadMs = g_keysReadMax = g_keysPrintMs = g_keysPrintMax = 0.0;
        }
      }
    }

  }


  // 14/11 (Filthy Casual port, vr_filthy_snacks): what a hotkey slot holds, and the pulled item used at the mouth
  bool vrHolsters8Key(int32_t slot, VrHotKeyItem& item) {
    if (slot < 0 || slot >= int32_t(VrHolsterCount))
      return false;

    item = g_keys[slot];
    return item.present;
  }


  bool vrWeaponIsTitanMarkerOrFlare(const uint8_t* form);   // vr_weapon_hand.cpp
  bool vrClimbEnsureLoop();                                 // vr_climb.cpp


  namespace {

    // 17/11: the same step as the PvP reward's hotkey (vr_net.cpp giveHotkeyGameList, NVCoop ba0e4b5): xNVSE's SetHotkeyItem gives an item with
    // no ExtraDataList a list of its own with no vtable, and the game's reset deletes it through that vtable (the crash closing the PvP room):
    // the item's stack gets a real list (the game's heap, the game's vtable) first
    bool giveHotkeyList(uintptr_t actor, void* form) {
      constexpr uintptr_t GetExtraByType    = 0x00410220;   // BaseExtraList::GetByType(type), thiscall
      constexpr uintptr_t GameHeapAlloc     = 0x00401000;   // FormHeap_Allocate(size), cdecl
      constexpr uint32_t  ExtraDataListVtbl = 0x010143E8;
      struct ListNode { void* data; ListNode* next; };

      if (!actor || !form || !VrGameMemory::readable(actor + 0x44, 8))
        return false;

      void* changes = reinterpret_cast<void* (__fastcall*)(void*, void*, uint32_t)>(GetExtraByType)(reinterpret_cast<void*>(actor + 0x44), nullptr, 0x15);

      if (!changes || !VrGameMemory::readable(reinterpret_cast<uintptr_t>(changes) + 0xC, 4))
        return false;

      void* data = *reinterpret_cast<void**>(reinterpret_cast<uintptr_t>(changes) + 0xC);

      if (!data || !VrGameMemory::readable(reinterpret_cast<uintptr_t>(data), 4))
        return false;

      ListNode* entries = *static_cast<ListNode**>(data);

      for (uint32_t guard = 0; entries && guard < 4096 && VrGameMemory::readable(reinterpret_cast<uintptr_t>(entries), 8) && entries->data;
           entries = entries->next, guard++) {
        auto** rec = static_cast<void**>(entries->data);   // {list of ExtraDataList*, count, form}

        if (!VrGameMemory::readable(reinterpret_cast<uintptr_t>(rec), 12) || rec[2] != form)
          continue;

        auto* lists = static_cast<ListNode*>(rec[0]);

        if (lists && VrGameMemory::readable(reinterpret_cast<uintptr_t>(lists), 8) && lists->data)
          return true;

        if (!lists) {
          lists = static_cast<ListNode*>(reinterpret_cast<void* (__cdecl*)(size_t)>(GameHeapAlloc)(sizeof(ListNode)));

          if (!lists)
            return false;

          lists->data = nullptr;
          lists->next = nullptr;
          rec[0] = lists;
        }

        void* list = reinterpret_cast<void* (__cdecl*)(size_t)>(GameHeapAlloc)(0x20);

        if (!list)
          return false;

        std::memset(list, 0, 0x20);
        *static_cast<uint32_t*>(list) = ExtraDataListVtbl;
        lists->data = list;
        return true;
      }

      return false;
    }

    const uint8_t* g_lastEquip = nullptr;
    uint64_t       g_pipUntil  = 0;
    uint64_t       g_assignAt  = 0;

  }


  void vrHolsters8NoteEquip(const uint8_t* weapon, int32_t type, bool pipBoyOpen, uint64_t now) {
    if (pipBoyOpen)
      g_pipUntil = now + 3000;

    if (weapon == g_lastEquip)
      return;

    g_lastEquip = weapon;

    // Only what the Pip-Boy equipped (open, or closed within 3 s): not a weapon drawn from a holster / the wheel (those are in a hotkey already), nor the
    // game's or a script's own change; guns and melee (not hand-to-hand, thrown or placed), not the Titan's marker nor the Vertibird's flare
    if (!g_holsters || !weapon || type < 1 || type > 8 || now > g_pipUntil || now - g_assignAt < 1500)
      return;

    if (!VrGameMemory::readable(reinterpret_cast<uintptr_t>(weapon) + VrGame::FormId, 4) || vrWeaponIsTitanMarkerOrFlare(weapon))
      return;

    refreshKeys(now, true);

    for (const VrHotKeyItem& key : g_keys) {
      if (key.present && key.form == weapon) {
        Logger::info("VR: Holsters: a weapon equipped from the Pip-Boy is in a hotkey already: its numbered holster draws it");
        return;
      }
    }

    // A long gun (rifle, automatic, handle, launcher, two-hand melee) on the back, a pistol or a one-hand melee at the lowest place
    const bool longGun = type == 2 || (type >= 5 && type <= 8);
    int32_t best = -1;
    float bestScore = 1e9f;

    for (uint32_t i = 0; i < VrHolsterCount; i++) {
      // the second place is the ammunition swap, never a hotkey (VrGameHotKeys); only free holsters that are on
      if (i == VrGame::HotKeyAmmoSwapSlot || !g_slot[i].on || g_keys[i].present)
        continue;

      float score = longGun ? g_slot[i].f * 10.0f - g_slot[i].u : g_slot[i].u * 10.0f - std::fabs(g_slot[i].r);

      if (score < bestScore) {
        bestScore = score;
        best = int32_t(i);
      }
    }

    if (best < 0) {
      Logger::info("VR: Holsters: a weapon equipped from the Pip-Boy has no free numbered holster (all on ones hold something): drawn from the shoulder / hip as MODWVR's");
      return;
    }

    g_assignAt = now;
    uint32_t formId = *reinterpret_cast<const uint32_t*>(reinterpret_cast<uintptr_t>(weapon) + VrGame::FormId);
    int32_t slot = best;
    float behind = g_slot[best].f;
    float up = g_slot[best].u;
    const char* name = VrGameMemory::readable(reinterpret_cast<uintptr_t>(weapon) + VrGame::WeaponFullName, 4)
      ? *reinterpret_cast<const char* const*>(reinterpret_cast<uintptr_t>(weapon) + VrGame::WeaponFullName) : nullptr;
    std::string label = name && VrGameMemory::readable(reinterpret_cast<uintptr_t>(name), 4) ? name : "?";

    static void* script = nullptr;
    static bool tried = false;

    if (!tried) {
      tried = true;
      script = vrNvseAvailable() ? vrNvseCompile("ref item\nfloat key\nfloat unusedA\nfloat unusedB\nBegin Function { item, key, unusedA, unusedB }\nSetHotkeyItem key item\nEnd\n") : nullptr;
    }

    static const bool lookup = VrGameMemory::matches(VrGame::FormById, VrGame::FormByIdPrologue, sizeof(VrGame::FormByIdPrologue));

    if (!script || !lookup || !vrClimbEnsureLoop()) {
      Logger::warn("VR: Holsters: a weapon equipped from the Pip-Boy could not be given a numbered holster (SetHotkeyItem is not there): drawn from the shoulder / hip");
      return;
    }

    vrNvseRunOnMainLoop([formId, slot, behind, up, longGun, label] {
      using FormByIdFn = void* (__cdecl*)(uint32_t id);
      void* item = reinterpret_cast<FormByIdFn>(VrGame::FormById)(formId);
      uintptr_t pc = VrGameMemory::readable(VrGame::Player, 4) ? *reinterpret_cast<const uintptr_t*>(VrGame::Player) : 0;

      if (!item || !giveHotkeyList(pc, item)) {
        Logger::warn(str::format("VR: Holsters: '", label, "' equipped from the Pip-Boy got no numbered holster: no extra list of the game's for it (not in the inventory?)"));
        return;
      }

      bool set = vrNvseRunRefNumbers(script, item, float(slot + 1), 0.0f, 0.0f);
      g_keysAt = 0;
      Logger::info(str::format("VR: Holsters: '", label, "' equipped from the Pip-Boy goes in holster ", slot + 1, " (", longGun ? "a long gun: the one most behind / highest"
        : "a pistol: the lowest", "; ", int(behind * 100.0f), " cm ahead of the eye, ", int(up * 100.0f), " cm up; ", behind < -0.10f ? "on the back" : "no free holster is behind you: move one there to have it on the back",
        "): ", set ? "set" : "NOT set"));
    }, "Holsters: Pip-Boy equip hotkey");
  }


  void VrHolsters8::itemUsed(uint32_t hand) {
    if (hand < 2 && m_item[hand].slot >= 0) {
      Logger::info(str::format("VR: Holsters: holster ", m_item[hand].slot + 1, "'s item used at the mouth (the ", hand ? "right" : "left",
        " hand): not put back"));
      m_item[hand] = Item();
    }
  }


  VrVector3 VrHolsters8::slotAt(uint32_t slot) const {
    const Slot& s = g_slot[slot];

    // 17/11 (MODWVR 1.1.6, fn 0x102225d0): a bone-anchored holster's place of this frame (worked out in update) in the same body frame as every other holster
    if (s.anchor >= 0 && s.wv)
      return m_eye + m_fwd * s.wf + m_rgt * s.wr + VrVector3 { 0.0f, s.wu, 0.0f };

    return m_eye + m_fwd * s.f + m_rgt * s.r + VrVector3 { 0.0f, s.u, 0.0f };
  }


  bool vrHolsters8BodyExportWanted() {
    return g_exportWanted;
  }


  void vrHolsters8RequestBodyExport(const char* why, uint32_t delayMs) {
    g_exportWhy    = why ? why : "";
    g_exportDelay  = delayMs;
    g_exportArm    = true;
    g_exportWanted = true;
  }


  bool vrHolsters8ExtraOwned(uint32_t extra) {
    load();
    return extra < VrHolsterExtraCount && g_extra[extra].known;
  }


  float vrHolsters8ExtraRadius(uint32_t extra) {
    load();
    return extra < VrHolsterExtraCount ? g_extra[extra].radius : DefaultRadius;
  }


  void vrSetHolsters8ExtraRadius(uint32_t extra, float radius) {
    load();

    if (extra < VrHolsterExtraCount && std::isfinite(radius))
      g_extra[extra].radius = std::clamp(radius, MinRadius, MaxRadius);
  }


  bool vrHolsters8ExtraOn(uint32_t extra) {
    load();
    return extra >= VrHolsterExtraCount || g_extra[extra].on;
  }


  void vrSetHolsters8ExtraOn(uint32_t extra, bool on) {
    load();

    if (extra >= VrHolsterExtraCount || g_extra[extra].on == on)
      return;

    g_extra[extra].on = on;
    bool saved = save();
    Logger::info(str::format("VR: Holsters: the ", ExtraNames[extra], on ? " switched on" : " switched off", saved ? "; saved to fnvvr\\holsters8.ini [FnvvrBodySlots]" : "; NOT saved"));
  }


  bool vrHolsters8ExtraSave() {
    load();
    return save();
  }


  bool vrHolsters8ExtraPlace(uint32_t extra, const VrVector3& head, VrVector3& at) {
    if (extra >= VrHolsterExtraCount)
      return false;

    const Extra& x = g_extra[extra];

    if (!x.known || x.anchor < 0 || !x.wv)
      return false;

    at = head + g_frameFwd * x.wf + g_frameRgt * x.wr + VrVector3 { 0.0f, x.wu, 0.0f };

    // 19/11: the pouch (and the spare drawn at it) never above PouchBelowEyes under the eyes, also while the eased place catches up
    if (extra == 1)
      at.y = std::min(at.y, head.y - PouchBelowEyes);

    return std::isfinite(at.x) && std::isfinite(at.y) && std::isfinite(at.z);
  }


  bool vrHolsters8PouchDiag(VrVector3& raw, VrVector3& eased, VrVector3& bone, VrVector3& frameFwd) {
    const Extra& x = g_extra[1];
    raw      = g_pouchRaw;
    eased    = { x.wf, x.wr, x.wu };
    bone     = g_pouchBone;
    frameFwd = g_frameFwd;
    return x.known && x.wv;
  }


  void vrHolsters8ExtraReport(uint32_t extra, const VrVector3& at, const VrVector3& head, float radius, bool on) {
    if (extra >= VrHolsterExtraCount || !std::isfinite(at.x) || !std::isfinite(at.y) || !std::isfinite(at.z))
      return;

    Extra& x = g_extra[extra];
    x.reported     = true;
    x.reportRel    = at - head;
    x.reportRadius = radius;
    x.reportOn     = on;
    x.reportAt     = g_lastNow;
  }


  bool vrHolsters8ExtraDrop(uint32_t extra, const VrVector3& hand, const VrVector3& head, const char* by) {
    load();

    if (extra >= VrHolsterExtraCount)
      return false;

    const Extra& x = g_extra[extra];
    std::string why = str::format("carried 3 s and let go by the ", by ? by : "?", " hand");
    return bindExtra(extra, hand - head, x.known ? x.radius : x.reportRadius, x.known ? x.on : x.reportOn, why.c_str());
  }


  void VrHolsters8::exportBody(const VrHolsters8Input& in) {
    // The body drawn the first time: written again 5 s later (its scale to the player's height settles meanwhile)
    if (!g_bodySeen && m_anchor[0].known && m_anchor[1].known) {
      g_bodySeen = true;
      vrHolsters8RequestBodyExport("the body first drawn", 5000);
    }

    if (!g_exportWanted)
      return;

    if (g_exportArm) {
      g_exportArm = false;
      g_exportAt  = in.now + g_exportDelay;
    }

    if (in.now < g_exportAt)
      return;

    if (!in.groundKnown || !m_anchor[0].known || !m_anchor[1].known) {
      if (in.now > g_exportAt + 3000)
        waitLog(2, !m_anchor[0].known || !m_anchor[1].known ? "the body is not drawn (no pelvis / chest bone)" : "the game's ground under the body not known", in.now);

      return;
    }

    bool anyJoint = false;

    for (uint32_t j = 0; j < VrHolsters8Input::JointCount; j++)
      anyJoint = anyJoint || in.joint[j].known;

    // The joints are taken from the frame after the wish (the body is posed after this update): 2 s for them at most
    if (!anyJoint && in.now < g_exportAt + 2000)
      return;

    // 22/11 (user: the editor drew a broken skeleton: the file of 00:36:50 was written while the arms were hidden, each arm joint at the shoulder at scale
    // 0.001): not written while an arm joint (shoulders, elbows, wrists: joints 4 to 9) is hidden; written on the first frame with the arms drawn, 30 s at
    // most (a body drawn without arms still gets its file, the hidden joints marked "collapsed")
    bool armsHidden = false;

    for (uint32_t j = 4; j <= 9 && j < VrHolsters8Input::JointCount; j++)
      armsHidden = armsHidden || (in.joint[j].known && in.jointScale[j] < 0.01f);

    if (armsHidden && in.now < g_exportAt + 30000) {
      waitLog(2, "the arms are hidden (an arm joint's scale under 0.01); written on the first frame with them drawn, 30 s at most", in.now);
      return;
    }

    g_exportWanted = false;
    waitLog(2, nullptr, in.now);

    // The frame: forward, right (the holsters' own, the body's heading), up; metres OF THE BODY (as the bone records: tracking metres / k); the origin is the game's
    // ground under the pelvis
    const float k = std::max(m_anchor[0].metre, 0.1f);
    const VrVector3 origin = { m_anchor[0].at.x, in.ground.y, m_anchor[0].at.z };

    auto vec = [] (float a, float b, float c) {
      char text[96];
      std::snprintf(text, sizeof(text), "[%.4f, %.4f, %.4f]", a, b, c);
      return std::string(text);
    };

    auto place = [&] (const VrVector3& p) {
      VrVector3 d = (p - origin) * (1.0f / k);
      return vec(vrDot(d, m_fwd), vrDot(d, m_rgt), d.y);
    };

    auto direction = [&] (const VrVector3& a) {
      return vec(vrDot(a, m_fwd), vrDot(a, m_rgt), a.y);
    };

    auto number = [] (float v) {
      char text[32];
      std::snprintf(text, sizeof(text), "%.4f", std::isfinite(v) ? v : 0.0f);
      return std::string(text);
    };

    auto frame = [&] (const VrHolsters8Input::Anchor& a, const char* bone, const std::string& extra) {
      return std::string("{ \"bone\": \"") + bone + "\", \"at\": " + place(a.at) + ", \"x\": " + direction(a.axis[0]) + ", \"y\": " + direction(a.axis[1])
        + ", \"z\": " + direction(a.axis[2]) + extra + " }";
    };

    static const char* const AnchorBones[10] = { "Bip01 Pelvis", "Bip01 Spine2", "Bip01 L Thigh", "Bip01 R Thigh", "Bip01 L Calf", "Bip01 R Calf",
      "Bip01 L UpperArm", "Bip01 R UpperArm", "Bip01 L Forearm", "Bip01 R Forearm" };
    static const char* const JointNames[VrHolsters8Input::JointCount] = { "head", "neck", "spine", "spine1", "left_shoulder", "right_shoulder", "left_elbow", "right_elbow",
      "left_wrist", "right_wrist", "left_hip", "right_hip", "left_knee", "right_knee", "left_ankle", "right_ankle" };
    static const char* const JointBones[VrHolsters8Input::JointCount] = { "Bip01 Head", "Bip01 Neck1", "Bip01 Spine", "Bip01 Spine1", "Bip01 L UpperArm", "Bip01 R UpperArm",
      "Bip01 L Forearm", "Bip01 R Forearm", "Bip01 L Hand", "Bip01 R Hand", "Bip01 L Thigh", "Bip01 R Thigh", "Bip01 L Calf", "Bip01 R Calf", "Bip01 L Foot", "Bip01 R Foot" };

    SYSTEMTIME st = { };
    GetLocalTime(&st);
    char when[64];
    std::snprintf(when, sizeof(when), "%04u-%02u-%02u %02u:%02u:%02u", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);

    const char* why = g_exportWhy;
    std::string json = "{\n";
    json += "  \"format\": \"fnvvr-holsters8-body\",\n  \"version\": 1,\n";
    json += std::string("  \"written\": \"") + when + "\",\n";
    json += std::string("  \"why\": \"") + (why ? why : "") + "\",\n";
    json += "  \"frame\": \"[forward, right, up] in metres of the body (the bone records' unit); origin: the game's ground under the pelvis; forward = the body's heading "
      "(the holsters' frame); x y z of a bone = its own axes (the columns of its world rotation)\",\n";
    json += "  \"metre\": " + number(k) + ",\n";
    json += "  \"bodyScale\": " + number(in.bodyScale) + ",\n";
    json += "  \"eye\": " + place(m_eye) + ",\n";
    json += "  \"trackingFloorUp\": " + number((0.0f - origin.y) / k) + ",\n";

    json += "  \"anchors\": {\n";

    // 22/11: a joint shrunk to nothing (scale < 0.01: the head and neck in first person, the arms while hidden) sits at its parent: "collapsed" tells the editor
    auto collapsed = [&] (uint32_t j) {
      return j < VrHolsters8Input::JointCount && in.joint[j].known && in.jointScale[j] < 0.01f ? std::string(", \"collapsed\": true") : std::string();
    };

    for (uint32_t a = 0; a < 10; a++) {
      json += std::string("    \"") + AnchorNames[a] + "\": " + (m_anchor[a].known ? frame(m_anchor[a], AnchorBones[a], ", \"metre\": " + number(m_anchor[a].metre)
        + (a >= 6 ? collapsed(a - 2) : std::string())) : std::string("null"));
      json += a + 1 < 10 ? ",\n" : "\n";
    }

    json += "  },\n  \"joints\": {\n";

    for (uint32_t j = 0; j < VrHolsters8Input::JointCount; j++) {
      json += std::string("    \"") + JointNames[j] + "\": " + (in.joint[j].known ? frame(in.joint[j], JointBones[j], ", \"scale\": " + number(in.jointScale[j]) + collapsed(j))
        : std::string("null"));
      json += j + 1 < VrHolsters8Input::JointCount ? ",\n" : "\n";
    }

    json += "  },\n  \"slots\": [\n";

    for (uint32_t i = 0; i < VrHolsterCount; i++) {
      const Slot& s = g_slot[i];
      bool anchored = s.anchor >= 0 && s.anchor < 10;
      std::string bone = "null";

      if (anchored && m_anchor[s.anchor].known) {
        const VrHolsters8Input::Anchor& a = m_anchor[s.anchor];
        bone = place(a.at + (a.axis[0] * s.local.x + a.axis[1] * s.local.y + a.axis[2] * s.local.z) * std::max(a.metre, 0.1f));
      }

      json += "    { \"slot\": " + std::to_string(i + 1) + ", \"on\": " + (s.on ? "true" : "false") + ", \"radius\": " + number(s.radius)
        + ", \"anchor\": " + (anchored ? std::string("\"") + AnchorNames[s.anchor] + "\"" : std::string("null"))
        + ", \"local\": " + (anchored ? vec(s.local.x, s.local.y, s.local.z) : std::string("null"))
        + ", \"position\": " + vec(s.f, s.r, s.u)
        + ", \"game\": " + place(slotAt(i)) + ", \"bone\": " + bone + " }";
      json += ",\n";
    }

    // 18/11: the stim (slot 9) and the ammunition pouch (slot 10): "game" is where their own systems had them (the last report), "anchor" null = FNVVR's own place
    for (uint32_t e = 0; e < VrHolsterExtraCount; e++) {
      const Extra& x = g_extra[e];
      bool anchored = x.known && x.anchor >= 0 && x.anchor < 10;
      std::string bone = "null";

      if (anchored && m_anchor[x.anchor].known) {
        const VrHolsters8Input::Anchor& a = m_anchor[x.anchor];
        bone = place(a.at + (a.axis[0] * x.local.x + a.axis[1] * x.local.y + a.axis[2] * x.local.z) * std::max(a.metre, 0.1f));
      }

      json += "    { \"slot\": " + std::to_string(VrHolsterCount + 1 + e) + ", \"key\": \"" + ExtraKeys[e] + "\", \"recorded\": " + (x.known ? "true" : "false")
        + ", \"on\": " + ((x.known ? x.on : x.reportOn) ? "true" : "false") + ", \"radius\": " + number(x.known ? x.radius : x.reportRadius)
        + ", \"anchor\": " + (anchored ? std::string("\"") + AnchorNames[x.anchor] + "\"" : std::string("null"))
        + ", \"local\": " + (anchored ? vec(x.local.x, x.local.y, x.local.z) : std::string("null"))
        + ", \"position\": " + vec(0.0f, 0.0f, 0.0f)
        + ", \"game\": " + (x.reported ? place(m_eye + x.reportRel) : std::string("null")) + ", \"bone\": " + bone + " }";
      json += e + 1 < VrHolsterExtraCount ? ",\n" : "\n";
    }

    json += "  ]\n}\n";

    std::wstring directory = vrModuleDirectory();

    if (directory.empty())
      return;

    std::wstring path = directory + L"fnvvr\\holsters8-body.json";
    std::wstring temp = path + L".tmp";
    FILE* file = _wfopen(temp.c_str(), L"wb");
    bool ok = file != nullptr;

    if (file) {
      ok = std::fwrite(json.data(), 1, json.size(), file) == json.size();
      ok = std::fclose(file) == 0 && ok;
    }

    ok = ok && MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING);

    uint32_t joints = 0;

    for (uint32_t j = 0; j < VrHolsters8Input::JointCount; j++)
      joints += in.joint[j].known ? 1 : 0;

    Logger::info(str::format("VR: Holsters: fnvvr\\holsters8-body.json ", ok ? "written" : "NOT written", " (", why ? why : "", "): ", joints, " joints, the body's scale ",
      in.bodyScale, ", ", k, " tracking metres a body metre; the pelvis ", int32_t((m_anchor[0].at.y - in.ground.y) / k * 100.0f), " cm and the eye ",
      int32_t((m_eye.y - in.ground.y) / k * 100.0f), " cm over the game's ground (for the holster editor's 'Carregar corpo do jogo')",
      armsHidden ? "; the arms still hidden after 30 s: their joints marked collapsed" : ""));
  }


  int32_t VrHolsters8::zoneOf(const VrVector3& hand, float margin) const {
    int32_t best = -1;
    float nearest = 1e9f;

    for (uint32_t i = 0; i < VrHolsterCount; i++) {
      if (!g_slot[i].on)
        continue;

      // Armed and carried holsters are not where a press starts (0x1021f5d0 takes the stored place)
      float d = vrLength(hand - slotAt(i));

      if (d <= g_slot[i].radius + margin && d / std::max(g_slot[i].radius, ResizeLeast) < nearest) {
        nearest = d / std::max(g_slot[i].radius, ResizeLeast);
        best = int32_t(i);
      }
    }

    return best;
  }


  void VrHolsters8::pulse(VrHolsters8Output& out, int32_t hand, float amp, float seconds) const {
    if (out.pulseCount < 4)
      out.pulses[out.pulseCount++] = { hand, amp, seconds };
  }


  bool VrHolsters8::takesGrip(uint32_t hand) const {
    return hand < 2 && g_holsters && (m_pending[hand] >= 0 || m_carry[hand].slot >= 0 || m_item[hand].slot >= 0
      || m_resizeHand == int32_t(hand) || vrOffhandHolds(hand));
  }


  bool VrHolsters8::weaponBound(const void*) {
    if (!g_holsters)
      return false;

    uint64_t now = GetTickCount64();

    if (now - m_boundAt > 1000) {
      m_boundAt = now;
      refreshKeys(now, true);
      m_bound = false;

      for (uint32_t i = 0; i < VrHolsterCount; i++)
        m_bound = m_bound || (g_slot[i].on && g_keys[i].present && g_keys[i].formType == VrGame::FormTypeWeapon && g_keys[i].worn);
    }

    return m_bound;
  }


  std::string VrHolsters8::toggle(int32_t slot, uint64_t now, VrHolsterPulse& out, int32_t hand) {
    load();
    std::string message;

    if (slot >= 0 && slot < int32_t(VrHolsterCount)) {
      Slot& s = g_slot[slot];
      s.on = !s.on;
      uint32_t i = uint32_t(slot);
      // Off and on again, it is at its place again (0x10220920)
      setDefault(i);

      for (uint32_t h = 0; h < 2; h++) {
        if (m_carry[h].slot == slot || m_pending[h] == slot) {
          m_carry[h] = Carry();
          m_pending[h] = -1;
        }

        if (m_item[h].slot == slot)
          m_item[h] = Item();
      }

      g_changed = now;
      bool saved = save();
      Logger::info(str::format("VR: Holsters: holster ", slot + 1, s.on ? " switched on" : " switched off", " on the hotkey wheel (back at its place", saved ? "; saved" : "; NOT saved",
        ")"));
      message = str::format("Holster ", slot + 1, s.on ? " on" : " off");
    } else {
      g_show = g_hide ? false : !g_show;
      g_hide = false;
      vrSetSlotBallsNever(false);
      g_changed = now;
      bool saved = save();
      Logger::info(str::format("VR: Holsters: the spheres are ", g_show ? "always shown" : "shown only when used", " (A on the hotkey wheel with no cell)", saved ? "; saved" : "; NOT saved"));
      message = g_show ? "Holsters: always shown" : "Holsters: shown when used";
    }

    out = { hand, 0.5f, 0.05f };
    return message;
  }


  namespace { bool g_holsterSpheres = false; }

  void vrSetHolsterSpheres(bool on) {
    g_holsterSpheres = on;
    Logger::info(str::format("VR: Holsters: the purple spheres around the numbered holsters ", on ? "drawn" : "not drawn, only their numbers and names (d3d9.vrHolsterSpheres)"));
  }

  bool vrHolsterSpheres() {
    return g_holsterSpheres;
  }


  // 01/12 (MODWVR 1.2's changelog: "haptic vibration while a hand is inside a virtual holster"; its fn 0x10262a60, the holsters' frame
  // driver): d3d9.vrHolsterInsideHaptic (True) and its strength d3d9.vrHolsterInsideHapticAmp (0.04, MODWVR's)
  namespace {
    bool  g_insideHaptic    = true;
    float g_insideHapticAmp = 0.04f;
  }

  void vrSetHolsterInsideHaptic(bool on, float amp) {
    g_insideHaptic    = on;
    g_insideHapticAmp = std::clamp(amp, 0.0f, 1.0f);
    Logger::info(str::format("VR: Holster haptic: ", on ? str::format("a hand inside a numbered holster or the backpack zone over a shoulder buzzes ",
      g_insideHapticAmp, " for 0.1 s every 90 ms (MODWVR 1.2)") : std::string("off"), " (d3d9.vrHolsterInsideHaptic, d3d9.vrHolsterInsideHapticAmp)"));
  }

  void vrSetHolsterInsideHapticOn(bool on) {
    if (g_insideHaptic != on) {
      g_insideHaptic = on;
      Logger::info(str::format("VR: Holster haptic: ", on ? "on" : "off", " (the VR menu)"));
    }
  }

  bool vrHolsterInsideHaptic() {
    return g_insideHaptic;
  }

  float vrHolsterInsideHapticAmp() {
    return g_insideHapticAmp;
  }


  int32_t VrHolsters8::insideHolster(uint32_t hand, const VrVector3& at) const {
    // MODWVR 1.2 fn 0x10260090 -> 0x1025ff20(f, r, u, 0, 0.02, hand): the holster that is on with the hand within its radius + 2 cm (nearest by
    // distance / radius), a holster riding the same arm's upper arm / forearm left out (bone >= 6 and bone & 1 == hand)
    if (!g_holsters || hand > 1)
      return -1;

    int32_t best = -1;
    float nearest = 1e9f;

    for (uint32_t i = 0; i < VrHolsterCount; i++) {
      if (!g_slot[i].on || (g_slot[i].anchor >= 6 && uint32_t(g_slot[i].anchor & 1) == hand))
        continue;

      float d = vrLength(at - slotAt(i));

      if (d <= g_slot[i].radius + PressMargin && d / std::max(g_slot[i].radius, ResizeLeast) < nearest) {
        nearest = d / std::max(g_slot[i].radius, ResizeLeast);
        best = int32_t(i);
      }
    }

    return best;
  }


  VrHolsterView VrHolsters8::view() const {
    return m_view;
  }


  bool VrHolsters8::placeOf(uint32_t slot, VrVector3& at, float& radius) const {
    if (slot >= VrHolsterCount || !m_axesKnown)
      return false;

    at = slotAt(slot);
    radius = g_slot[slot].radius;
    return true;
  }


  void VrHolsters8::placeHolsters(float dt) {
    // 17/11 (MODWVR 1.1.6, fn 0x102225d0, found in the binary): every frame, for each holster bound to a bone (not the one being carried), the bone's world transform times the
    // saved offset in its own axes is the holster's world place; it is turned into the body frame (forward, right, up: the same conversion the hands get, fn 0x10223490) and
    // written where the other holsters' places are, so the zones and the spheres read one array. Nothing is smoothed there: MODWVR's body is tracked. Ours is the game's animated
    // skeleton (its lean and steps move the pelvis and chest by centimetres), so the place is eased with a 0.25 s time constant in the body frame
    {
      static bool said = false;

      if (!said) {
        said = true;
        Logger::info("VR: Holsters: bone-anchored holsters placed as MODWVR 1.1.6 does (fn 0x102225d0): each frame the bone's world transform x the saved offset, turned into the body frame "
          "(forward, right, up from the eye) like a hand, one array for the zones and the spheres; eased 0.25 s (our body is animated, not tracked)");
      }

      const float ease = 1.0f - std::exp(-dt / 0.25f);

      for (uint32_t i = 0; i < VrHolsterCount; i++) {
        Slot& s = g_slot[i];
        bool carried = false;

        for (uint32_t h = 0; h < 2; h++)
          carried = carried || (m_carry[h].armed && m_carry[h].slot == int32_t(i));

        if (s.anchor < 0 || s.anchor >= 10 || !m_anchor[s.anchor].known) {
          s.wv = false;
          continue;
        }

        if (carried)
          continue;

        const VrHolsters8Input::Anchor& a = m_anchor[s.anchor];
        // 18/11: x y z in the body's metres (MODWVR's x U; the editor's reference body): a.metre tracking metres each
        VrVector3 world = a.at + (a.axis[0] * s.local.x + a.axis[1] * s.local.y + a.axis[2] * s.local.z) * std::max(a.metre, 0.1f);
        VrVector3 dv = world - m_eye;
        float f = std::clamp(vrDot(dv, m_fwd), -1.5f, 1.5f);
        float r = std::clamp(vrDot(dv, m_rgt), -1.5f, 1.5f);
        float u = std::clamp(dv.y, -1.5f, 1.5f);

        if (!s.wv || dt <= 0.0f) {
          s.wf = f;
          s.wr = r;
          s.wu = u;
          s.wv = true;
        } else {
          s.wf += (f - s.wf) * ease;
          s.wr += (r - s.wr) * ease;
          s.wu += (u - s.wu) * ease;
        }
      }
    }
  }


  void VrHolsters8::updatePlaces(const VrHolsters8Input& in) {
    for (int a = 0; a < 10; a++)
      m_anchor[a] = in.anchor[a];

    load();

    float dt = m_tick ? std::min(float(in.now - m_tick) / 1000.0f, MaxFrame) : 0.0f;
    m_tick = in.now;
    m_view = VrHolsterView();

    {
      static bool said = false;

      if (!said) {
        said = true;
        Logger::info("VR: Holsters: the numbered holsters' own update is not running (Troca de arma = Roleta, a hand-to-hand weapon or d3d9.vrHolsters8 = False): the places on the "
          "bones (holsters, the stim at the neck, the ammunition pouch), their move into fnvvr\\holsters8.ini and fnvvr\\holsters8-body.json are kept up to date on their own");
      }
    }

    for (uint32_t h = 0; h < 2; h++) {
      m_pending[h] = -1;
      m_carry[h]   = Carry();
    }

    if (!in.active || !in.axesKnown || in.recentred) {
      dropExtras(in.now, !in.active ? "not in game in first person (a menu, a loading screen, V.A.T.S., third person, a Titan / aircraft)" : in.recentred ? "a recentre this frame"
        : "the body's heading not known");
      return;
    }

    m_axesKnown = true;
    m_eye = in.head.position;
    m_fwd = in.forward;
    m_rgt = in.right;
    placeHolsters(dt);
    updateExtras(in.now, dt, m_anchor, m_eye, m_fwd, m_rgt);
    exportBody(in);
  }


  VrHolsters8Output VrHolsters8::update(const VrHolsters8Input& in) {
    for (int a = 0; a < 10; a++)
      m_anchor[a] = in.anchor[a];

    VrHolsters8Output out;
    load();

    float dt = m_tick ? std::min(float(in.now - m_tick) / 1000.0f, MaxFrame) : 0.0f;
    m_tick = in.now;
    m_view = VrHolsterView();

    if (!g_holsters) {
      dropExtras(in.now, "the numbered holsters are off (d3d9.vrHolsters8 = False)");
      return out;
    }

    // A holster the menu switched: its pull, hold, carry and item pulled out are dropped
    if (g_clearMask) {
      for (uint32_t s = 0; s < VrHolsterCount; s++) {
        if (!(g_clearMask & (1u << s)))
          continue;

        for (uint32_t h = 0; h < 2; h++) {
          if (m_carry[h].slot == int32_t(s) || m_pending[h] == int32_t(s)) {
            m_carry[h] = Carry();
            m_pending[h] = -1;
          }

          if (m_item[h].slot == int32_t(s))
            m_item[h] = Item();
        }
      }

      g_clearMask = 0;
    }

    if (!in.active || !in.axesKnown || in.recentred) {
      // Not in game (a menu, V.A.T.S., a vehicle, third person): every gesture forgotten
      for (uint32_t h = 0; h < 2; h++) {
        m_pending[h] = -1;
        m_carry[h]   = Carry();
        m_item[h]    = Item();
        m_gripWas[h] = gripHeld(in, h);
      }

      m_resizeHand = -1;
      m_equipHand  = -1;
      dropExtras(in.now, !in.active ? "not in game in first person (a menu, a loading screen, V.A.T.S., third person, a vehicle)" : in.recentred ? "a recentre this frame"
        : "the body's heading not known");
      return out;
    }

    m_axesKnown = true;
    m_eye = in.head.position;
    m_fwd = in.forward;
    m_rgt = in.right;

    placeHolsters(dt);

    // 18/11: the stim and the pouch on their bones, the same way (and moved into this file once, where they are)
    updateExtras(in.now, dt, m_anchor, m_eye, m_fwd, m_rgt);

    // 18/11: fnvvr\holsters8-body.json for the holster editor (on load, the body first seen, a calibration, a save)
    exportBody(in);

    // The weapon equipped for a draw: drawn once it is the equipped one and the game is settled
    if (m_equipHand >= 0) {
      refreshKeys(in.now, false);
      const VrHotKeyItem& it = g_keys[m_equipSlot];

      if (it.present && it.worn && in.action == -1 && !in.weaponOut && m_pending[0] < 0 && m_pending[1] < 0) {
        out.drawHand = m_equipHand;
        Logger::info(str::format("VR: Holsters: '", it.name, "' equipped from holster ", m_equipSlot + 1, ": drawn by the ", m_equipHand == 0 ? "left" : "right", " hand"));
        m_equipHand = -1;
      } else if (in.now - m_equipSince > EquipWaitMs) {
        Logger::info(str::format("VR: Holsters: holster ", m_equipSlot + 1, "'s weapon was not equipped in ", EquipWaitMs, " ms: the draw is called off"));
        m_equipHand = -1;
      }
    }

    for (uint32_t i = 0; i < 2; i++) {
      bool held = gripHeld(in, i);
      bool rise = held && !m_gripWas[i];
      m_gripWas[i] = held;
      uint32_t o = 1 - i;
      Carry& c = m_carry[i];
      const VrVector3& hp = in.hand[i].position;
      const char* name = i ? "right" : "left";

      // The magazine editor uses the grips; a hand taking something else starts nothing
      if (in.editHold || !in.tracked[i]) {
        if (c.slot >= 0 || m_pending[i] >= 0)
          Logger::info("VR: Holsters: the hand is busy: the pull / the move is dropped");

        c = Carry();
        m_pending[i] = -1;
        continue;
      }

      // An item pulled out of a holster: the grip opened first, it goes back; else hold A / X
      if (m_item[i].slot >= 0) {
        Item& item = m_item[i];

        if (!held) {
          Logger::info(str::format("VR: Holsters: holster ", item.slot + 1, "'s item put back into its holster (the ", name, " grip opened)"));
          pulse(out, int32_t(i), 0.25f, 0.03f);
          item = Item();
        } else if (g_holdUse) {
          out.takeKey[i] = true;

          if (in.key[i]) {
            item.held += dt;

            if (item.held >= UseSeconds) {
              refreshKeys(in.now, true);
              const VrHotKeyItem& it = g_keys[item.slot];

              if (!it.present || it.count == 0) {
                Logger::info(str::format("VR: Holsters: holster ", item.slot + 1, "'s item is gone: nothing used"));
                item = Item();
              } else if ((lowerHas(it.name, "stimpak") || lowerHas(it.name, "doctor's bag") || lowerHas(it.name, "doctors bag")) && healthFull()) {
                // MODWVR: 'health full - kept in the inventory' (the game's own message)
                if (!item.refusedFull) {
                  item.refusedFull = true;
                  out.message = vrOptionsMenuEnglish() ? "You are already at full health." : "Sua vida já está cheia.";
                  Logger::info(str::format("VR: Holsters: hold ", i ? "A" : "X", " on '", it.name, "' (holster ", item.slot + 1, "): health full, not used (kept)"));
                }

                pulse(out, int32_t(i), 0.2f, 0.03f);
                item.held = 0.0f;
              } else if (VrGameHotKeys::use(uint32_t(item.slot))) {
                Logger::info(str::format("VR: Holsters: hold ", i ? "A" : "X", " 1 s on '", it.name, "' (holster ", item.slot + 1, "): used"));
                pulse(out, int32_t(i), 0.8f, 0.12f);
                item = Item();
                out.usedHand[i] = true;
              } else {
                Logger::info(str::format("VR: Holsters: hold ", i ? "A" : "X", " on '", it.name, "' (holster ", item.slot + 1, "): the game refused it now"));
                pulse(out, int32_t(i), 0.15f, 0.02f);
                item.held = 0.0f;
              }
            }
          } else {
            item.held = 0.0f;
            item.refusedFull = false;
          }
        }

        continue;
      }

      if (c.slot < 0) {
        // The press in a holster: its pull waits, its hold is timed; nothing while the other hand carries one (0x1021db70)
        // (FNVVR: not with a weapon out - MODWVR starts the 3 s hold then too, which a left hand supporting a gun near the belly would do by itself)
        if (rise && !in.busy[i] && !m_carry[o].armed && (!in.weaponOut || vrDualWieldEnabled())) {
          int32_t z = zoneOf(hp, PressMargin);

          // 07/12 (Visible Holsters, vr_vis_holsters.cpp): a holster whose weapon is shown is also pressed at that weapon's grip, out of its sphere
          if (z < 0)
            z = vrVisHolsterGripSlot(hp);

          if (z >= 0) {
            // 07/12 (Visible Holsters' GripToDraw): a holster that shows a weapon draws only when the grip closes at the weapon's own grip, and not while
            // its weapon is kept on a shoulder; the 3 s hold to move the holster still works there (no pull)
            float gripUnits = 0.0f;
            int32_t rule = vrVisHolsterGripRule(uint32_t(z), hp, gripUnits);
            c.slot = z;
            // 16/11: with a weapon out only the pull works (a second gun); the 3 s move is not timed
            c.timer = in.weaponOut ? -1.0f : 0.0f;
            c.armed = false;
            m_pending[i] = rule >= 2 ? -1 : z;
            refreshKeys(in.now, true);
            pulse(out, int32_t(i), 0.2f, 0.02f);
            Logger::info(str::format("VR: Holsters: the ", name, " grip pressed in holster ", z + 1, " ('", g_keys[z].present ? g_keys[z].name : std::string("empty"),
              "'): take the hand out of it to pull, hold it there ", HoldSeconds, " s to move it"));
          }
        }

        continue;
      }

      // A press began in holster c.slot
      if (!held) {
        if (c.armed) {
          // Let go while carrying: it is where the hand is (0x1021af26)
          VrVector3 dv = hp - m_eye;
          Slot& s = g_slot[c.slot];
          s.f = std::clamp(vrDot(dv, m_fwd), -1.5f, 1.5f);
          s.r = std::clamp(vrDot(dv, m_rgt), -1.5f, 1.5f);
          s.u = std::clamp(dv.y, -1.5f, 1.5f);

          // 17/11 (MODWVR 1.1.6): dropped, it is bound to the nearest of the body's bones (the arm bones too) with the place in that bone's own axes, and follows it
          {
            int best = -1;
            float nearest = 1e9f;

            for (int a = 0; a < 10; a++) {
              if (!m_anchor[a].known)
                continue;

              float d = vrLength(hp - m_anchor[a].at);

              if (d < nearest) {
                nearest = d;
                best = a;
              }
            }

            if (best >= 0 && nearest < 1.0f) {
              // 18/11: in the body's metres (as the file and the editor have them), not tracking metres
              VrVector3 rel = (hp - m_anchor[best].at) * (1.0f / std::max(m_anchor[best].metre, 0.1f));
              s.anchor = int8_t(best);
              s.wv = false;
              s.local  = { vrDot(rel, m_anchor[best].axis[0]), vrDot(rel, m_anchor[best].axis[1]), vrDot(rel, m_anchor[best].axis[2]) };
              Logger::info(str::format("VR: Holsters: holster ", c.slot + 1, " bound to the ", AnchorNames[best], " (", int32_t(nearest * 100.0f), " cm away): ", int32_t(s.local.x * 100.0f), " ",
                int32_t(s.local.y * 100.0f), " ", int32_t(s.local.z * 100.0f), " cm in its own axes; it follows that bone"));
            } else {
              s.anchor = -1;
              s.wv = false;
            }
          }

          g_changed = in.now;
          bool saved = save();
          pulse(out, int32_t(i), 0.6f, 0.08f);
          Logger::info(str::format("VR: Holsters: holster ", c.slot + 1, " moved by the ", name, " hand to ", int32_t(s.f * 100.0f), " cm forward, ", int32_t(s.r * 100.0f),
            " cm right, ", int32_t(s.u * 100.0f), " cm up from the eye, ", int32_t(s.radius * 100.0f + 0.5f), " cm round", saved ? " (saved to fnvvr\\holsters8.ini)" : " (NOT saved)"));

          if (m_resizeHand >= 0)
            m_resizeHand = -1;
        } else if (c.timer > 0.0f || m_pending[i] >= 0) {
          Logger::info(str::format("VR: Holsters: the ", name, " grip let go in holster ", c.slot + 1, " before 3 s: nothing moved"));
        }

        c = Carry();
        m_pending[i] = -1;
        continue;
      }

      if (c.armed) {
        // Carried: the other hand's grip resizes it by the ratio of its distance now to when it took hold (0x1021b1c0)
        bool otherHeld = gripHeld(in, o);
        bool otherRise = otherHeld && !m_gripWas[o];
        Slot& s = g_slot[c.slot];

        if (m_resizeHand < 0 && otherRise) {
          float d = vrLength(in.hand[o].position - hp);

          if (d > ResizeLeast) {
            m_resizeHand  = int32_t(o);
            m_resizeDist0 = d;
            m_resizeRad0  = s.radius;
            m_resizeStep  = int32_t(s.radius * 100.0f);
            pulse(out, int32_t(o), 0.5f, 0.05f);
            Logger::info(str::format("VR: Holsters: holster ", c.slot + 1, " is resized by the other hand (", int32_t(d * 100.0f), " cm apart, ", int32_t(s.radius * 100.0f + 0.5f), " cm round)"));
          }
        } else if (m_resizeHand == int32_t(o)) {
          if (!otherHeld) {
            m_resizeHand = -1;
            g_changed = in.now;
            save();
            Logger::info(str::format("VR: Holsters: holster ", c.slot + 1, " resized to ", int32_t(s.radius * 100.0f + 0.5f), " cm round"));
          } else {
            float d = vrLength(in.hand[o].position - hp);
            s.radius = std::clamp(m_resizeRad0 * d / std::max(m_resizeDist0, ResizeLeast), MinRadius, MaxRadius);
            int32_t step = int32_t(s.radius * 100.0f);

            if (step != m_resizeStep) {
              m_resizeStep = step;
              pulse(out, int32_t(o), 0.25f, 0.015f);
            }
          }
        }

        continue;
      }

      // Held, not carried yet: the pull (the hand out of the holster) and the 3 s hold (the hand in it)
      float d = vrLength(hp - slotAt(uint32_t(c.slot)));
      float radius = g_slot[c.slot].radius;

      if (m_pending[i] >= 0 && d > radius + PullMargin) {
        int32_t slot = c.slot;
        c = Carry();
        m_pending[i] = -1;
        refreshKeys(in.now, true);
        const VrHotKeyItem& it = g_keys[slot];

        if (!it.present) {
          pulse(out, int32_t(i), 0.15f, 0.02f);
          Logger::info(str::format("VR: Holsters: pulled from holster ", slot + 1, ": nothing is on that hotkey"));
        } else if (it.formType == VrGame::FormTypeWeapon && in.weaponOut && vrDualWieldEnabled()) {
          // 16/11 (MODWVR 1.1.6): a weapon is out: this one is the SECOND gun (vr_offhand.cpp decides and logs)
          out.offhandHand  = int32_t(i);
          out.offhandSlot  = slot;
          out.offhandForm  = it.form;
          out.offhandCount = it.count;
          out.offhandName  = it.name;
        } else if (it.formType == VrGame::FormTypeWeapon) {
          if (in.weaponOut || in.action != -1 || m_equipHand >= 0) {
            pulse(out, int32_t(i), 0.15f, 0.02f);
            Logger::info(str::format("VR: Holsters: '", it.name, "' pulled from holster ", slot + 1, " refused: ", in.weaponOut ? "a weapon is out already" : "the game is busy with an equip / reload"));
          } else if (it.worn) {
            out.drawHand = int32_t(i);
            pulse(out, int32_t(i), 0.35f, 0.04f);
            Logger::info(str::format("VR: Holsters: '", it.name, "' drawn by the ", name, " hand from holster ", slot + 1));
          } else if (VrGameHotKeys::use(uint32_t(slot))) {
            m_equipHand  = int32_t(i);
            m_equipSlot  = slot;
            m_equipSince = in.now;
            pulse(out, int32_t(i), 0.35f, 0.04f);
            Logger::info(str::format("VR: Holsters: '", it.name, "' pulled from holster ", slot + 1, ": equipped, then drawn by the ", name, " hand"));
          } else {
            pulse(out, int32_t(i), 0.15f, 0.02f);
            Logger::info(str::format("VR: Holsters: '", it.name, "' pulled from holster ", slot + 1, ": the game would not equip it now"));
          }
        } else {
          // Anything else is pulled out: in the hand until the grip opens (hold A / X uses it)
          if (m_item[o].slot == slot)
            m_item[o] = Item();

          m_item[i].slot  = slot;
          m_item[i].since = in.now;
          m_item[i].held  = 0.0f;
          m_item[i].refusedFull = false;
          pulse(out, int32_t(i), 0.35f, 0.04f);
          out.message = g_holdUse ? str::format("'", it.name, "': hold ", i ? "A" : "X", " to use it") : std::string();
          Logger::info(str::format("VR: Holsters: '", it.name, "' pulled out of holster ", slot + 1, " by the ", name, " hand", g_holdUse ? str::format(": hold ", i ? "A" : "X", " 1 s to use it, open the grip to put it back") : std::string()));
        }

        continue;
      }

      if (d > radius) {
        // Out of its zone before 3 s: no move (0x1021b0f3); the pull may still come
        if (c.timer > 0.0f)
          Logger::info(str::format("VR: Holsters: the ", name, " hand left holster ", c.slot + 1, " before 3 s: not moved"));

        c.timer = -1.0f;
        continue;
      }

      if (c.timer < 0.0f)
        continue;

      c.timer += dt;

      if (c.timer >= HoldSeconds) {
        c.armed = true;
        m_pending[i] = -1;
        pulse(out, int32_t(i), 1.0f, 0.25f);
        Logger::info(str::format("VR: Holsters: the ", name, " hand held holster ", c.slot + 1, " 3 s: it follows the hand until the grip opens (the other hand's grip resizes it)"));

        // What it held goes back (0x1021b168)
        for (uint32_t h = 0; h < 2; h++) {
          if (m_item[h].slot == c.slot)
            m_item[h] = Item();
        }
      }
    }

    // What is shown: the holsters that are on, always or for 3 s after a change, and while a hand moves one or is in one
    bool moving = false;
    bool recent = g_changed && in.now - g_changed < ShownMs;
    refreshKeys(in.now, false);

    for (uint32_t i = 0; i < VrHolsterCount; i++) {
      m_view.at[i]     = slotAt(i);
      m_view.radius[i] = g_slot[i].radius;
      m_view.name[i]   = g_keys[i].present ? g_keys[i].name : std::string();
    }

    for (uint32_t h = 0; h < 2; h++) {
      if (m_carry[h].armed && m_carry[h].slot >= 0) {
        m_view.at[m_carry[h].slot] = in.hand[h].position;
        moving = true;
      }
    }

    bool touching = false;

    for (uint32_t i = 0; i < VrHolsterCount; i++) {
      bool hand = false;

      for (uint32_t h = 0; h < 2; h++)
        hand = hand || (in.tracked[h] && vrLength(in.hand[h].position - m_view.at[i]) <= g_slot[i].radius + PullMargin);

      touching = touching || hand;
      m_view.visible[i] = g_slot[i].on && !g_hide && (g_show || recent || moving || hand);
    }

    (void) touching;
    m_view.moving = moving;
    return out;
  }


  // ---- the numbers at the holsters ----

  namespace {

    constexpr uint32_t LabelWidth  = 128;
    constexpr uint32_t LabelHeight = 96;
    constexpr float    LabelMeters = 0.07f;
    constexpr float    MaxPitch    = 1.05f;

    const VrPanelId LabelIds[VrHolsterCount] = {
      VrPanelId::HolsterNum1, VrPanelId::HolsterNum2, VrPanelId::HolsterNum3, VrPanelId::HolsterNum4,
      VrPanelId::HolsterNum5, VrPanelId::HolsterNum6, VrPanelId::HolsterNum7, VrPanelId::HolsterNum8 };

  }


  VrHolsterLabels::Label::Label(VrPainter& painter, IVRBackend& backend, VrPanelId id)
  : panel(painter, backend, id), list(LabelWidth, LabelHeight) { }


  VrHolsterLabels::VrHolsterLabels(VrPainter& painter, IVRBackend& backend, VrGameImages& images)
  : m_images(images) {
    for (uint32_t i = 0; i < VrHolsterCount; i++)
      m_labels[i] = new Label(painter, backend, LabelIds[i]);
  }


  VrHolsterLabels::~VrHolsterLabels() {
    for (Label* label : m_labels)
      delete label;
  }


  void VrHolsterLabels::hideAll() {
    for (Label* label : m_labels) {
      if (label)
        label->panel.hide();
    }
  }


  void VrHolsterLabels::update(const VrPose& head, const VrHolsterView& view) {
    if (m_failed) {
      return;
    }

    for (uint32_t i = 0; i < VrHolsterCount; i++) {
      Label& label = *m_labels[i];

      if (!view.visible[i]) {
        label.panel.hide();
        continue;
      }

      std::string text = std::to_string(i + 1) + "|" + view.name[i];

      if (!label.drawn || text != label.text) {
        const VrColour plate = { 0.0f, 0.0f, 0.0f, 0.55f };
        float w = float(label.list.width()), h = float(label.list.height());
        label.list.clear();
        label.list.fillRoundedRect(0.0f, 0.0f, w, h, 0.2f * h, plate);

        if (const VrPaintFont* font = m_images.font()) {
          VrColour colour = VrGameImages::hudColour();
          bool name = !view.name[i].empty();
          label.list.drawTextBlock(*font, std::to_string(i + 1), 0.5f * w, name ? 0.36f * h : 0.5f * h, 0.9f * w, 1.0f, 0.6f, 1, colour);

          if (name)
            label.list.drawTextBlock(*font, view.name[i], 0.5f * w, 0.78f * h, 0.94f * w, 0.5f, 0.6f, 1, colour.faded(0.8f));
        }

        if (!label.panel.paint(label.list)) {
          Logger::err("VR: Failed to draw a holster's number, the numbers are not shown");
          m_failed = true;
          hideAll();
          return;
        }

        label.text  = text;
        label.drawn = true;
      }

      VrPose pose = vrComputePanelPoseTowards(head, view.at[i], vrLength(view.at[i] - head.position), MaxPitch);
      pose.position = view.at[i];
      label.panel.show(pose, LabelMeters);
    }
  }

}
