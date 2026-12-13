#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <unordered_set>
#include <vector>

#include "vr_weapon_tables.h"

#include "../../util/com/com_pointer.h"
#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_module_path.h"

namespace dxvk {

  namespace {

    bool g_tables   = true;
    bool g_reticle  = true;
    bool g_fileRows = true;

    bool g_read = false;
    vrtables::Tables g_t;

    /// Most refused lines written one by one (the count is always logged)
    constexpr uint32_t RejectLogsMost = 60;

    std::string narrow(const std::wstring& w) {
      if (w.empty())
        return std::string();

      int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), int(w.size()), nullptr, 0, nullptr, nullptr);
      std::string s(size_t(std::max(n, 0)), '\0');

      if (n > 0)
        WideCharToMultiByte(CP_UTF8, 0, w.c_str(), int(w.size()), &s[0], n, nullptr, nullptr);

      return s;
    }

    bool readFile(const std::wstring& path, std::string& out) {
      FILE* file = _wfopen(path.c_str(), L"rb");

      if (!file)
        return false;

      out.clear();
      char buffer[16384];
      size_t got;

      while ((got = std::fread(buffer, 1, sizeof(buffer), file)) > 0 && out.size() < (8u << 20))
        out.append(buffer, got);

      std::fclose(file);
      return true;
    }

    /// The *.txt files of one table folder
    void collect(const std::wstring& folder, const std::string& label, int rank, std::vector<vrtables::Fragment>& out) {
      WIN32_FIND_DATAW fd;
      HANDLE h = FindFirstFileW((folder + L"*.txt").c_str(), &fd);

      if (h == INVALID_HANDLE_VALUE)
        return;

      do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
          continue;

        vrtables::Fragment f;
        f.name  = narrow(fd.cFileName);
        f.label = label + ": " + f.name;
        f.rank  = rank;

        if (readFile(folder + fd.cFileName, f.text))
          out.push_back(std::move(f));
        else
          Logger::warn(str::format("VR: Weapon tables: ", f.label, " could not be read"));
      } while (FindNextFileW(h, &fd));

      FindClose(h);
    }

    bool isFolder(const std::wstring& path) {
      DWORD a = GetFileAttributesW(path.c_str());
      return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
    }

    // Every weapon pack folder under Data\NVSE\Plugins that has the tables (named in the log by number only), then Data\fnvvr
    void readAll() {
      if (g_read)
        return;

      g_read = true;
      std::wstring data = vrModuleDirectory() + L"Data\\";
      std::vector<vrtables::Fragment> weapons, scopes;
      uint32_t folders = 0;

      {
        WIN32_FIND_DATAW fd;
        std::wstring plugins = data + L"NVSE\\Plugins\\";
        HANDLE h = FindFirstFileW((plugins + L"*").c_str(), &fd);

        if (h != INVALID_HANDLE_VALUE) {
          do {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fd.cFileName[0] == L'.')
              continue;

            std::wstring folder = plugins + fd.cFileName + L"\\";
            bool w = isFolder(folder + L"weapons.d"), s = isFolder(folder + L"scopes.d");

            if (!w && !s)
              continue;

            std::string label = str::format("plugin folder ", ++folders);

            if (w)
              collect(folder + L"weapons.d\\", label + " weapons.d", 0, weapons);
            if (s)
              collect(folder + L"scopes.d\\", label + " scopes.d", 0, scopes);
          } while (FindNextFileW(h, &fd));

          FindClose(h);
        }
      }

      collect(data + L"fnvvr\\weapons.d\\", "fnvvr weapons.d", 1, weapons);
      collect(data + L"fnvvr\\scopes.d\\", "fnvvr scopes.d", 1, scopes);

      g_t = vrtables::readTables(std::move(weapons), std::move(scopes));

      uint32_t keys = 0;

      for (const auto& w : g_t.weapons)
        keys += uint32_t(w.second.keys.size());

      Logger::info(str::format("VR: Weapon tables: ", g_t.weapons.size(), " weapon(s) with ", keys, " key(s) from ", g_t.weaponFiles.size(),
        " weapons.d file(s) (", g_t.weaponLines, " line(s)); ", g_t.scopes.size(), " lens row(s) from ", g_t.scopeFiles.size(), " scopes.d file(s) (",
        g_t.scopeLines, " line(s), ", g_t.scopeRemoved, " taken away by '-'); ", folders, " weapon pack folder(s) under NVSE\\Plugins; ",
        g_t.rejects.size(), " refused; ", g_t.skippedFiles.size(), " file(s) for MODWVR before 1.2 skipped"));

      for (const std::string& f : g_t.weaponFiles)
        Logger::info(str::format("VR: Weapon tables: read ", f));
      for (const std::string& f : g_t.scopeFiles)
        Logger::info(str::format("VR: Weapon tables: read ", f));
      for (const std::string& f : g_t.skippedFiles)
        Logger::info(str::format("VR: Weapon tables: skipped ", f, " (rows for MODWVR before 1.2; FNVVR has the 1.2 rows built in)"));

      uint32_t n = 0;

      for (const vrtables::Reject& r : g_t.rejects) {
        if (++n > RejectLogsMost) {
          Logger::warn(str::format("VR: Weapon tables: ... and ", g_t.rejects.size() - RejectLogsMost, " more refused"));
          break;
        }

        Logger::warn(str::format("VR: Weapon tables: refused in ", r.from.file, " line ", r.from.line, " (", r.table, ", '", r.what, "'): ", r.why));
      }
    }

    // ----------------------------------------------------------------------------------------------------------------------------
    // Reticle textures

    struct Reticle {
      Com<IDirect3DTexture9> texture;
      bool tried = false;
    };

    IDirect3DDevice9* g_reticleDevice = nullptr;
    std::map<std::string, Reticle> g_reticles;

    uint32_t maskShift(uint32_t mask) {
      uint32_t shift = 0;

      while (mask && !(mask & 1)) {
        mask >>= 1;
        shift++;
      }

      return shift;
    }

    /// DXT1/3/5 as they are, 32-bit (any channel order, with or without alpha) as A8R8G8B8; nothing else
    Com<IDirect3DTexture9> readDds(IDirect3DDevice9* device, const std::wstring& path, std::string& why) {
      Com<IDirect3DTexture9> texture;
      std::string data;

      if (!readFile(path, data)) {
        why = "not there (loose files only)";
        return texture;
      }

      if (data.size() <= 128 || std::memcmp(data.data(), "DDS ", 4) != 0) {
        why = "not a DDS";
        return texture;
      }

      auto u32 = [&] (size_t o) { uint32_t v; std::memcpy(&v, &data[o], 4); return v; };
      uint32_t height = u32(12), width = u32(16), mips = u32(28), flags = u32(80), fourCC = u32(84), bits = u32(88);
      uint32_t rMask = u32(92), gMask = u32(96), bMask = u32(100), aMask = u32(104);

      D3DFORMAT format = D3DFMT_UNKNOWN;
      uint32_t blockBytes = 16;
      bool compressed = (flags & 4) != 0;

      if (compressed) {
        if (fourCC == MAKEFOURCC('D', 'X', 'T', '1')) { format = D3DFMT_DXT1; blockBytes = 8; }
        else if (fourCC == MAKEFOURCC('D', 'X', 'T', '3')) format = D3DFMT_DXT3;
        else if (fourCC == MAKEFOURCC('D', 'X', 'T', '5')) format = D3DFMT_DXT5;
      } else if ((flags & 0x40) && bits == 32 && rMask && gMask && bMask) {
        format = D3DFMT_A8R8G8B8;
      }

      if (format == D3DFMT_UNKNOWN) {
        why = compressed ? "a compressed format other than DXT1/3/5" : str::format("a ", bits, "-bit format (32-bit or DXT only)");
        return texture;
      }

      if (!width || !height || width > 4096 || height > 4096) {
        why = "an unusable size";
        return texture;
      }

      mips = std::clamp(mips, 1u, 13u);
      uint32_t levels = 0;
      size_t offset = 128;

      auto levelBytes = [&] (uint32_t w, uint32_t h) {
        return compressed ? size_t(std::max(1u, (h + 3) / 4)) * std::max(1u, (w + 3) / 4) * blockBytes : size_t(w) * h * 4;
      };

      for (uint32_t level = 0; level < mips; level++) {
        size_t bytes = levelBytes(std::max(1u, width >> level), std::max(1u, height >> level));

        if (offset + bytes > data.size())
          break;

        offset += bytes;
        levels++;
      }

      if (!levels || FAILED(device->CreateTexture(width, height, levels, 0, format, D3DPOOL_MANAGED, &texture, nullptr))) {
        why = "the texture could not be made";
        return Com<IDirect3DTexture9>();
      }

      offset = 128;
      uint32_t rs = maskShift(rMask), gs = maskShift(gMask), bs = maskShift(bMask), as = maskShift(aMask);

      for (uint32_t level = 0; level < levels; level++) {
        uint32_t w = std::max(1u, width >> level), h = std::max(1u, height >> level);
        D3DLOCKED_RECT locked = { };

        if (FAILED(texture->LockRect(level, &locked, nullptr, 0))) {
          why = "the texture could not be filled";
          return Com<IDirect3DTexture9>();
        }

        auto* out = static_cast<uint8_t*>(locked.pBits);

        if (compressed) {
          uint32_t rows = std::max(1u, (h + 3) / 4), rowBytes = std::max(1u, (w + 3) / 4) * blockBytes;

          for (uint32_t r = 0; r < rows; r++)
            std::memcpy(out + size_t(r) * locked.Pitch, &data[offset + size_t(r) * rowBytes], rowBytes);
        } else {
          for (uint32_t y = 0; y < h; y++) {
            auto* line = reinterpret_cast<uint32_t*>(out + size_t(y) * locked.Pitch);

            for (uint32_t x = 0; x < w; x++) {
              uint32_t p;
              std::memcpy(&p, &data[offset + (size_t(y) * w + x) * 4], 4);
              uint32_t r = (p & rMask) >> rs, g = (p & gMask) >> gs, b = (p & bMask) >> bs;
              uint32_t a = aMask ? (p & aMask) >> as : 255u;
              line[x] = (std::min(a, 255u) << 24) | (std::min(r, 255u) << 16) | (std::min(g, 255u) << 8) | std::min(b, 255u);
            }
          }
        }

        texture->UnlockRect(level);
        offset += levelBytes(w, h);
      }

      return texture;
    }

    /// Applied now by FNVVR (the others are kept for later and only named in the log)
    bool appliedKey(const std::string& key) {
      return key == "scopereticle" || key == "scopecone" || key == "scopehideopen";
    }

  }


  void vrWeaponTablesConfigure(bool tables, bool reticle, bool fileRows) {
    g_tables   = tables;
    g_reticle  = reticle;
    g_fileRows = fileRows;
    Logger::info(str::format("VR: Weapon tables: d3d9.vrWeaponTables ", tables ? "on" : "off",
      " (weapons.d / scopes.d of weapon packs made for the MODWVR Weapon Extender, and Data\\fnvvr's own, read at the first weapon; scopecone=, scopehideopen=)",
      ", d3d9.vrScopeTableReticle ", reticle ? "on" : "off", " (scopereticle=: the weapon's own reticle in the scope)",
      ", d3d9.vrScopeFileRows ", fileRows ? "on" : "off", " (scopes.d lens rows before FNVVR's and MODWVR's own)"));
  }

  bool vrWeaponTablesOn() {
    return g_tables;
  }

  bool vrScopeTableReticleOn() {
    return g_tables && g_reticle;
  }

  bool vrScopeFileRowsOn() {
    return g_tables && g_fileRows;
  }

  const vrtables::WeaponRow* vrWeaponTableRow(const std::string& editorId) {
    if (!g_tables || editorId.empty())
      return nullptr;

    readAll();
    auto it = g_t.weapons.find(vrtables::lower(editorId));
    return it != g_t.weapons.end() ? &it->second : nullptr;
  }

  const vrtables::KeyValue* vrWeaponTableKey(const vrtables::WeaponRow* row, const char* key) {
    if (!row || !key)
      return nullptr;

    auto it = row->keys.find(key);
    return it != row->keys.end() ? &it->second : nullptr;
  }

  const vrtables::ScopeRow* vrWeaponTableScopeRow(const std::string& editorId, uint32_t mask) {
    if (!vrScopeFileRowsOn() || editorId.empty())
      return nullptr;

    readAll();
    auto it = g_t.scopes.find(str::format(vrtables::lower(editorId), "@", mask));
    return it != g_t.scopes.end() ? &it->second : nullptr;
  }

  void vrWeaponTablesNoteWeapon(const void* form, const char* name, const std::string& editorId, uint32_t mask,
      const vrtables::ScopeRow* lensUsed, bool lensNodeMissing) {
    // Once per weapon and its mods (a mod can change its lens row)
    static std::unordered_set<uint64_t> noted;

    if (!g_tables || !form || noted.size() > 4096 || !noted.insert((uint64_t(reinterpret_cast<uintptr_t>(form)) << 3) | (mask & 7)).second)
      return;

    const vrtables::WeaponRow* row = vrWeaponTableRow(editorId);
    const vrtables::ScopeRow* lens = vrWeaponTableScopeRow(editorId, mask);
    std::string who = str::format("'", name ? name : "", "' (", editorId, "@", mask, ")");

    if (!row && !lens) {
      Logger::info(str::format("VR: Weapon tables: ", who, ": not in weapons.d nor scopes.d"));
      return;
    }

    if (row) {
      std::string applied, kept;

      for (const auto& [key, v] : row->keys) {
        if (!appliedKey(key)) {
          kept += (kept.empty() ? "" : ", ") + key;
          continue;
        }

        bool on = key == "scopereticle" ? vrScopeTableReticleOn() : true;
        std::string value = key == "scopereticle" ? vrtables::fileOf(v.value) : v.value;
        applied += str::format(applied.empty() ? "" : "; ", key, "=", value, " (", v.from.file, " line ", v.from.line,
          v.overrode ? ", over an earlier line" : "", on ? ")" : ") NOT applied: d3d9.vrScopeTableReticle off");
      }

      Logger::info(str::format("VR: Weapon tables: ", who, ": weapons.d ", applied.empty() ? std::string("gives nothing FNVVR uses") : applied,
        kept.empty() ? std::string() : str::format("; kept, not used by FNVVR: ", kept)));
    }

    if (lens) {
      std::string words = str::format(lens->rect ? " rect" : "", lens->twin ? " twin" : "", lens->plain ? " plain" : "");
      Logger::info(str::format("VR: Weapon tables: ", who, ": scopes.d lens row (", lens->from.file, " line ", lens->from.line,
        lens->overrode ? ", over an earlier file's" : "", "): node '", lens->node, "', centre ", lens->centre.x, " ", lens->centre.y, " ", lens->centre.z,
        ", radius ", lens->radius, ", ", lens->magnification, "x", words, lens == lensUsed ? ": APPLIED (d3d9.vrScopeFileRows)"
        : lensNodeMissing ? ": NOT applied, its node is not in the model" : ": NOT applied (the gun shows no scope now)"));
    }
  }

  IDirect3DTexture9* vrWeaponTablesReticle(IDirect3DDevice9* device, const char* path) {
    if (!device || !path || !*path || !vrScopeTableReticleOn())
      return nullptr;

    if (device != g_reticleDevice) {
      g_reticles.clear();
      g_reticleDevice = device;
    }

    Reticle& r = g_reticles[vrtables::lower(path)];

    if (!r.tried) {
      r.tried = true;
      std::string why;
      std::wstring full = vrModuleDirectory() + L"Data\\" + str::tows(path);
      r.texture = readDds(device, full, why);

      D3DSURFACE_DESC desc = { };

      if (r.texture != nullptr && SUCCEEDED(r.texture->GetLevelDesc(0, &desc)))
        Logger::info(str::format("VR: Weapon tables: the reticle ", vrtables::fileOf(path), " read (", desc.Width, "x", desc.Height, ", ",
          r.texture->GetLevelCount(), " level(s), format ", uint32_t(desc.Format), ")"));
      else
        Logger::warn(str::format("VR: Weapon tables: the reticle ", vrtables::fileOf(path), " ", why, ": the scope keeps FNVVR's own reticle"));
    }

    return r.texture.ptr();
  }

}
