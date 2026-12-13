#pragma once

// 05/12 (user: "take these modifications and do them in our mod"; C:/src/fnv-re/weapon-extender-analise.md): the per-weapon tables
// of the MODWVR Weapon Extender, read as that plugin reads them, so that a weapon pack's patch made for it works with FNVVR unchanged.
// Pure C++ (no game, no D3D): vr_weapon_tables.cpp uses it in the game, weapon-ext-scratch/selftest uses it offline on real files.
//
// weapons.d/*.txt: one line per weapon, '<editor id> key=value key=value ...'; ';' or '#' at the line's start = a comment, a token
//   starting with ';' ends the line; files are read in the order of their NAMES; a later line for the same weapon adds keys or
//   overrides the earlier ones. Editor IDs and keys are compared in lower case; values are kept as written.
// scopes.d/*.txt: '<editor id>@<mods 0..7> = <node> x y z radius magnification [rect hw hh corner] [twin x y z fx fy fz ux uy uz] [plain]'
//   ('*' = the model root; the centre in that node's own space; the 1.2 words in any order, each once). FNVVR's own addition:
//   '<editor id>@<mods> = -' takes away the row an earlier file gave (so a row that needs a mesh edit FNVVR does not make can be
//   switched off by a file of ours). A later row with the same key replaces the earlier one.
// Files whose name ends in '_pre120' (rows for MODWVR before 1.2, which the Extender skips on 1.2) are skipped: FNVVR has the 1.2
//   rows built in (vr_scope_table.h ModwvrScopeLenses12).

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <map>
#include <sstream>
#include <string>
#include <vector>

namespace dxvk {
namespace vrtables {

  struct Vec3 {
    float x = 0.0f, y = 0.0f, z = 0.0f;
  };

  /// Where a value came from (the file's name only, its line)
  struct Source {
    std::string file;
    uint32_t    line = 0;
  };

  struct KeyValue {
    std::string value;
    Source      from;
    /// The value replaced an earlier one (another line or file)
    bool        overrode = false;
  };

  struct WeaponRow {
    std::string editorId;                     // lower case
    std::string written;                      // as the last line wrote it
    std::map<std::string, KeyValue> keys;     // lower-case key -> value
  };

  struct ScopeRow {
    std::string editorId;                     // lower case
    uint32_t    mask = 0;
    std::string node;                         // '*' or a node's name
    Vec3        centre;
    float       radius = 0.0f;
    float       magnification = 0.0f;
    bool        rect = false;
    float       halfWidth = 0.0f, halfHeight = 0.0f, corner = 0.0f;
    bool        twin = false;
    Vec3        twinCentre, twinForward, twinUp;
    bool        plain = false;
    Source      from;
    bool        overrode = false;
  };

  struct Reject {
    std::string table;                        // "weapons.d" / "scopes.d"
    Source      from;
    std::string what;                         // the key or the editor id it was about
    std::string why;
  };

  /// One file to read: the name it sorts by (its own file name), a label for the logs, its text
  struct Fragment {
    std::string name;
    std::string label;
    std::string text;
    /// 0 = a weapon pack's folder (NVSE\Plugins\<any>), 1 = FNVVR's own (Data\fnvvr): FNVVR's own come after all the others
    int         rank = 0;
  };

  struct Tables {
    std::map<std::string, WeaponRow> weapons;               // lower-case editor id
    std::map<std::string, ScopeRow>  scopes;                // '<editor id>@<mask>'
    std::vector<Reject>              rejects;
    std::vector<std::string>         skippedFiles;          // file names (the '_pre120' ones)
    std::vector<std::string>         weaponFiles, scopeFiles;
    uint32_t                         weaponLines = 0, scopeLines = 0, scopeRemoved = 0;
  };

  // ----------------------------------------------------------------------------------------------------------------------------

  inline std::string lower(std::string s) {
    for (char& c : s)
      c = char(std::tolower(uint8_t(c)));
    return s;
  }

  inline std::string trim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(uint8_t(s[a])))
      a++;
    while (b > a && std::isspace(uint8_t(s[b - 1])))
      b--;
    return s.substr(a, b - a);
  }

  inline bool endsWith(const std::string& s, const std::string& end) {
    return s.size() >= end.size() && lower(s.substr(s.size() - end.size())) == end;
  }

  inline bool parseFloat(const std::string& s, float& out) {
    if (s.empty())
      return false;

    char* end = nullptr;
    out = std::strtof(s.c_str(), &end);
    return end && *end == '\0' && std::isfinite(out);
  }

  inline bool parseInt(const std::string& s, int& out) {
    if (s.empty())
      return false;

    char* end = nullptr;
    long v = std::strtol(s.c_str(), &end, 10);
    out = int(v);
    return end && *end == '\0';
  }

  inline std::vector<std::string> split(const std::string& s, char by) {
    std::vector<std::string> out;
    std::string part;
    std::istringstream in(s);

    while (std::getline(in, part, by))
      out.push_back(part);

    if (!s.empty() && s.back() == by)
      out.push_back(std::string());

    return out;
  }

  inline std::vector<std::string> lines(const std::string& text) {
    std::vector<std::string> out;
    size_t start = 0;

    // A UTF-8 byte order mark
    if (text.size() >= 3 && uint8_t(text[0]) == 0xEF && uint8_t(text[1]) == 0xBB && uint8_t(text[2]) == 0xBF)
      start = 3;

    while (start <= text.size()) {
      size_t end = text.find('\n', start);

      if (end == std::string::npos)
        end = text.size();

      std::string line = text.substr(start, end - start);

      if (!line.empty() && line.back() == '\r')
        line.pop_back();

      out.push_back(line);
      start = end + 1;
    }

    return out;
  }

  inline std::vector<std::string> tokens(const std::string& line) {
    std::vector<std::string> out;
    std::istringstream in(line);
    std::string t;

    while (in >> t) {
      if (t[0] == ';')
        break;

      out.push_back(t);
    }

    return out;
  }

  // ----------------------------------------------------------------------------------------------------------------------------
  // weapons.d keys: what each takes. Applied by FNVVR now: scopereticle, scopecone, scopehideopen (vr_weapon_tables.h); the others are
  // kept (logged by name) for later.

  enum class KeyKind { Flag, Float, Text, Path, Colour, Shape, Hinge, List };

  struct KeySpec {
    const char* name;
    KeyKind     kind;
    float       least, most;   // Float
  };

  constexpr KeySpec WeaponKeys[] = {
    { "openbolt",       KeyKind::Flag,  0, 1 },     { "openstroke",     KeyKind::Flag,  0, 1 },
    { "scopereticle",   KeyKind::Path,  0, 0 },     { "scopeshape",     KeyKind::Shape, 0, 0 },
    { "scopeboth",      KeyKind::Flag,  0, 1 },     { "scopecone",      KeyKind::Float, 1, 89 },
    { "removemag",      KeyKind::Flag,  0, 1 },     { "laser",          KeyKind::Text,  0, 0 },
    { "lasercolour",    KeyKind::Colour, 0, 0 },    { "laserrange",     KeyKind::Float, 1, 8191 },
    { "shotgun",        KeyKind::Flag,  0, 1 },     { "pump",           KeyKind::Flag,  0, 1 },
    { "boltlock",       KeyKind::Flag,  0, 1 },     { "manuallock",     KeyKind::Flag,  0, 1 },
    { "boltride",       KeyKind::Text,  0, 0 },     { "boltridetravel", KeyKind::Float, -1000, 1000 },
    { "boltridescale",  KeyKind::Float, -100, 100 },{ "boltrideslide",  KeyKind::Flag,  0, 1 },
    { "laserhideopen",  KeyKind::Flag,  0, 1 },     { "scopehideopen",  KeyKind::Flag,  0, 1 },
    { "bayonet",        KeyKind::List,  0, 0 },     { "bayonetmod",     KeyKind::List,  0, 0 },
    { "bayonetweap",    KeyKind::Text,  0, 0 },     { "bayonetx",       KeyKind::Float, -1000, 1000 },
    { "bayonetoffopen", KeyKind::Flag,  0, 1 },     { "semiauto",       KeyKind::Flag,  0, 1 },
    { "selfloading",    KeyKind::Flag,  0, 1 },     { "tubechamber",    KeyKind::Flag,  0, 1 },
    { "noport",         KeyKind::Flag,  0, 1 },     { "shellrelease",   KeyKind::Flag,  0, 1 },
    { "twinhinge",      KeyKind::Hinge, 0, 0 },
  };

  inline const KeySpec* keySpec(const std::string& key) {
    for (const KeySpec& k : WeaponKeys) {
      if (key == k.name)
        return &k;
    }

    return nullptr;
  }

  inline bool isImage(const std::string& v) {
    return endsWith(v, ".dds") || endsWith(v, ".png") || endsWith(v, ".bmp") || endsWith(v, ".jpg");
  }

  /// The scopeshape= forms the Extender documents: circle, square, rect:W,H, roundrect:W,H,R, ellipse:W,H, polygon:N[,rot],
  /// superellipse:W,H,P, binocular:SEP,R[,rot[,shift]], or an image's path
  inline std::string checkShape(const std::string& v) {
    if (isImage(v))
      return std::string();

    std::string kind = lower(v.substr(0, v.find(':')));
    std::vector<std::string> args;

    if (v.find(':') != std::string::npos)
      args = split(v.substr(v.find(':') + 1), ',');

    for (const std::string& a : args) {
      float f;

      if (!parseFloat(a, f))
        return "a number of the shape is not a number";
    }

    size_t n = args.size();

    if (kind == "circle" || kind == "square")
      return n == 0 ? std::string() : "takes no numbers";
    if (kind == "rect" || kind == "ellipse")
      return n == 2 ? std::string() : "takes 2 numbers";
    if (kind == "roundrect" || kind == "superellipse")
      return n == 3 ? std::string() : "takes 3 numbers";
    if (kind == "polygon")
      return n == 1 || n == 2 ? std::string() : "takes 1 or 2 numbers";
    if (kind == "binocular")
      return n >= 2 && n <= 4 ? std::string() : "takes 2 to 4 numbers";

    return "not a shape the Extender knows";
  }

  /// Empty when the value suits the key, else why not
  inline std::string checkValue(const KeySpec& spec, const std::string& value) {
    if (value.empty())
      return "no value";

    float f;

    switch (spec.kind) {
      case KeyKind::Flag:
        return value == "0" || value == "1" ? std::string() : "not 0 or 1";
      case KeyKind::Float:
        if (!parseFloat(value, f))
          return "not a number";
        return f >= spec.least && f <= spec.most ? std::string() : "out of range";
      case KeyKind::Text:
      case KeyKind::List:
        return std::string();
      case KeyKind::Path:
        return lower(value) == "none" || endsWith(value, ".dds") ? std::string() : "neither 'none' nor a .dds path";
      case KeyKind::Colour: {
        std::string c = lower(value);
        return c == "red" || c == "green" || c == "blue" ? std::string() : "not red, green or blue";
      }
      case KeyKind::Shape:
        return checkShape(value);
      case KeyKind::Hinge: {
        std::vector<std::string> p = split(value, ',');
        float a, b;
        return p.size() == 4 && !p[0].empty() && !p[1].empty() && parseFloat(p[2], a) && parseFloat(p[3], b)
          ? std::string() : "not '<node>,<node>,<number>,<number>'";
      }
    }

    return std::string();
  }

  inline void readWeapons(Tables& t, const Fragment& f) {
    uint32_t number = 0;

    for (const std::string& raw : lines(f.text)) {
      number++;
      std::string line = trim(raw);

      if (line.empty() || line[0] == ';' || line[0] == '#')
        continue;

      std::vector<std::string> tok = tokens(line);

      if (tok.empty())
        continue;

      Source at = { f.label, number };

      if (tok[0].find('=') != std::string::npos) {
        t.rejects.push_back({ "weapons.d", at, tok[0], "the line starts with a key, not an editor id" });
        continue;
      }

      if (tok.size() == 1) {
        t.rejects.push_back({ "weapons.d", at, tok[0], "an editor id with no key" });
        continue;
      }

      t.weaponLines++;
      std::string id = lower(tok[0]);
      WeaponRow& row = t.weapons[id];
      row.editorId = id;
      row.written  = tok[0];

      for (size_t i = 1; i < tok.size(); i++) {
        size_t eq = tok[i].find('=');

        if (eq == std::string::npos || eq == 0) {
          t.rejects.push_back({ "weapons.d", at, tok[0] + " " + tok[i], "not key=value" });
          continue;
        }

        std::string key = lower(tok[i].substr(0, eq)), value = tok[i].substr(eq + 1);
        const KeySpec* spec = keySpec(key);

        if (!spec) {
          t.rejects.push_back({ "weapons.d", at, tok[0] + " " + key, "a key the Extender does not document" });
          continue;
        }

        std::string why = checkValue(*spec, value);

        if (!why.empty()) {
          t.rejects.push_back({ "weapons.d", at, tok[0] + " " + key, why });
          continue;
        }

        auto old = row.keys.find(key);
        bool overrode = old != row.keys.end() && old->second.value != value;
        row.keys[key] = { value, at, overrode || (old != row.keys.end() && old->second.overrode) };
      }

      if (row.keys.empty())
        t.weapons.erase(id);
    }
  }

  inline void readScopes(Tables& t, const Fragment& f) {
    uint32_t number = 0;

    for (const std::string& raw : lines(f.text)) {
      number++;
      std::string line = trim(raw);

      if (line.empty() || line[0] == ';' || line[0] == '#')
        continue;

      Source at = { f.label, number };
      size_t eq = line.find('=');

      if (eq == std::string::npos) {
        t.rejects.push_back({ "scopes.d", at, line.substr(0, 40), "no '='" });
        continue;
      }

      std::string key = lower(trim(line.substr(0, eq)));
      size_t atSign = key.find('@');
      int mask = -1;

      if (atSign == std::string::npos || atSign == 0 || !parseInt(key.substr(atSign + 1), mask) || mask < 0 || mask > 7) {
        t.rejects.push_back({ "scopes.d", at, key, "not '<editor id>@<0..7>'" });
        continue;
      }

      std::vector<std::string> tok = tokens(line.substr(eq + 1));
      t.scopeLines++;

      if (tok.size() == 1 && tok[0] == "-") {
        if (t.scopes.erase(key))
          t.scopeRemoved++;
        else
          t.rejects.push_back({ "scopes.d", at, key, "'-' but no earlier row to take away" });
        continue;
      }

      if (tok.size() < 6) {
        t.rejects.push_back({ "scopes.d", at, key, "fewer than 6 fields (node x y z radius magnification)" });
        continue;
      }

      ScopeRow row;
      row.editorId = key.substr(0, atSign);
      row.mask     = uint32_t(mask);
      row.node     = tok[0];
      row.from     = at;
      float v[5];
      bool numbers = true;

      for (int i = 0; i < 5; i++)
        numbers = numbers && parseFloat(tok[size_t(1 + i)], v[i]);

      if (!numbers) {
        t.rejects.push_back({ "scopes.d", at, key, "x y z radius magnification: not all numbers" });
        continue;
      }

      row.centre        = { v[0], v[1], v[2] };
      row.radius        = v[3];
      row.magnification = v[4];

      if (!(row.radius > 0.0f) || row.radius > 100.0f) {
        t.rejects.push_back({ "scopes.d", at, key, "the radius is not between 0 and 100 units" });
        continue;
      }

      if (std::fabs(v[0]) > 1000.0f || std::fabs(v[1]) > 1000.0f || std::fabs(v[2]) > 1000.0f) {
        t.rejects.push_back({ "scopes.d", at, key, "the centre is more than 1000 units from its node" });
        continue;
      }

      std::string why;
      size_t i = 6;

      while (i < tok.size() && why.empty()) {
        std::string word = lower(tok[i]);
        auto numbersAt = [&] (size_t from, size_t count, float* out) {
          if (from + count > tok.size())
            return false;
          for (size_t k = 0; k < count; k++) {
            if (!parseFloat(tok[from + k], out[k]))
              return false;
          }
          return true;
        };

        if (word == "rect" && !row.rect) {
          float r[3] = { };
          if (!numbersAt(i + 1, 3, r))
            why = "'rect' needs 3 numbers";
          else if (r[0] <= 0.0f || r[1] <= 0.0f || r[2] < 0.0f)
            why = "'rect' sides must be above 0, the corner not below 0";
          row.rect = true;
          row.halfWidth = r[0]; row.halfHeight = r[1]; row.corner = r[2];
          i += 4;
        } else if (word == "twin" && !row.twin) {
          float r[9] = { };
          if (!numbersAt(i + 1, 9, r))
            why = "'twin' needs 9 numbers";
          row.twin = true;
          row.twinCentre  = { r[0], r[1], r[2] };
          row.twinForward = { r[3], r[4], r[5] };
          row.twinUp      = { r[6], r[7], r[8] };
          i += 10;
        } else if (word == "plain" && !row.plain) {
          row.plain = true;
          i += 1;
        } else {
          why = "unknown or repeated word '" + tok[i] + "' after the 6 fields";
        }
      }

      if (!why.empty()) {
        t.rejects.push_back({ "scopes.d", at, key, why });
        continue;
      }

      auto old = t.scopes.find(key);
      row.overrode = old != t.scopes.end();
      t.scopes[key] = row;
    }
  }

  /// All fragments of one table in the order the Extender reads them: a weapon pack's by file name (its folder as the tie-break, by
  /// label), then FNVVR's own (Data\fnvvr) by file name
  inline void sortFragments(std::vector<Fragment>& files) {
    std::stable_sort(files.begin(), files.end(), [] (const Fragment& a, const Fragment& b) {
      if (a.rank != b.rank)
        return a.rank < b.rank;
      std::string an = lower(a.name), bn = lower(b.name);
      if (an != bn)
        return an < bn;
      return lower(a.label) < lower(b.label);
    });
  }

  inline bool skippedName(const std::string& name) {
    std::string stem = lower(name);
    size_t dot = stem.rfind('.');

    if (dot != std::string::npos)
      stem = stem.substr(0, dot);

    return endsWith(stem, "_pre120");
  }

  inline Tables readTables(std::vector<Fragment> weaponFiles, std::vector<Fragment> scopeFiles) {
    Tables t;
    sortFragments(weaponFiles);
    sortFragments(scopeFiles);

    for (const Fragment& f : weaponFiles) {
      if (skippedName(f.name)) {
        t.skippedFiles.push_back("weapons.d " + f.label);
        continue;
      }

      t.weaponFiles.push_back(f.label);
      readWeapons(t, f);
    }

    for (const Fragment& f : scopeFiles) {
      if (skippedName(f.name)) {
        t.skippedFiles.push_back("scopes.d " + f.label);
        continue;
      }

      t.scopeFiles.push_back(f.label);
      readScopes(t, f);
    }

    return t;
  }

  /// The file name alone ("reticle_acog.dds" from a path), for the logs
  inline std::string fileOf(const std::string& path) {
    size_t slash = path.find_last_of("\\/");
    return slash == std::string::npos ? path : path.substr(slash + 1);
  }

}
}
