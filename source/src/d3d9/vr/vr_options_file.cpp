#include <windows.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <cmath>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_module_path.h"
#include "vr_options_file.h"

namespace dxvk {

  namespace {

    constexpr size_t MaxFileSize = 64 * 1024;

    std::wstring folderPath() {
      std::wstring directory = vrModuleDirectory();
      return directory.empty() ? directory : directory + L"fnvvr\\";
    }

    // 05/12 night (perf-0512): 'Key=Value' lines (no sections, no comments), the key in lower case
    std::map<std::string, std::string> keyValues(const std::string& text) {
      std::map<std::string, std::string> out;
      size_t at = 0;

      while (at < text.size()) {
        size_t end = text.find('\n', at);
        std::string line = text.substr(at, end == std::string::npos ? std::string::npos : end - at);
        at = end == std::string::npos ? text.size() : end + 1;

        while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t'))
          line.pop_back();

        size_t eq = line.find('=');

        if (line.empty() || line[0] == ';' || line[0] == '#' || line[0] == '[' || eq == std::string::npos)
          continue;

        std::string key = line.substr(0, eq), value = line.substr(eq + 1);

        while (!key.empty() && (key.back() == ' ' || key.back() == '\t'))
          key.pop_back();

        while (!value.empty() && (value[0] == ' ' || value[0] == '\t'))
          value.erase(0, 1);

        for (char& c : key)
          c = char(std::tolower(static_cast<unsigned char>(c)));

        out[key] = value;
      }

      return out;
    }

    // the same value written two ways (true / 1, 1.0 / 1)
    bool sameValue(std::string a, std::string b) {
      auto low = [] (std::string& s) { for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c))); };
      low(a);
      low(b);

      if (a == "true") a = "1";
      if (a == "false") a = "0";
      if (b == "true") b = "1";
      if (b == "false") b = "0";

      if (a == b)
        return true;

      char* ea = nullptr;
      char* eb = nullptr;
      double x = std::strtod(a.c_str(), &ea), y = std::strtod(b.c_str(), &eb);
      return !a.empty() && !b.empty() && !*ea && !*eb && std::fabs(x - y) <= 1e-4 * std::max(1.0, std::fabs(x));
    }

    void selfCheck(const std::string& file, const VrOptions& options) {
      std::map<std::string, std::string> saved = keyValues(file), taken = keyValues(vrFormatOptions(options));
      uint32_t lost = 0;

      // 05/12 round 9 (perf-0512; 052325: 'renderscale=112 ... not read back (kept 122)'): RenderScale is written from Fsr3Area when the
      // '% da area' row was chosen, and not read then (vr_system.cpp): not a lost key
      const bool areaChosen = saved.count("fsr3area") != 0;

      for (const auto& kv : saved) {
        if (areaChosen && kv.first == "renderscale")
          continue;

        auto found = taken.find(kv.first);

        if (found != taken.end() && sameValue(kv.second, found->second))
          continue;

        if (lost++ < 40)
          Logger::warn(str::format("VR options: ", kv.first, "=", kv.second, " in the file was not read back (kept ",
            found == taken.end() ? std::string("default: the save does not write it") : found->second, ")"));
      }

      Logger::info(str::format("VR options self-check: ", saved.size(), " keys in vr_options.ini, ", saved.size() - lost, " read back as written, ",
        lost, " not"));
    }

    // the safe write and the burst coalescing
    std::mutex g_saveLock;
    bool       g_pending = false;
    VrOptions  g_pendingOptions;
    uint32_t   g_coalesced = 0;
    std::chrono::steady_clock::time_point g_lastWrite;

    bool writeNow(const VrOptions& options, const char* why) {
      std::wstring folder = folderPath();

      if (folder.empty())
        return false;

      CreateDirectoryW(folder.c_str(), nullptr);
      std::wstring path = folder + L"vr_options.ini", temp = path + L".tmp";
      std::string text = vrFormatOptions(options);
      HANDLE file = CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH, nullptr);

      if (file == INVALID_HANDLE_VALUE) {
        Logger::warn(str::format("VR: Could not write ", str::fromws(temp.c_str())));
        return false;
      }

      DWORD written = 0;
      bool ok = WriteFile(file, text.data(), DWORD(text.size()), &written, nullptr) && written == text.size();
      ok = FlushFileBuffers(file) && ok;
      CloseHandle(file);
      ok = ok && MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);

      if (!ok) {
        Logger::warn(str::format("VR: Could not write ", str::fromws(path.c_str()), " (the old file kept)"));
        return false;
      }

      g_lastWrite = std::chrono::steady_clock::now();
      Logger::info(str::format("VR options saved: ", keyValues(text).size(), " keys (", why, g_coalesced ? str::format(", ", g_coalesced + 1, " changes in 0.3 s") : std::string(),
        ")"));
      g_coalesced = 0;
      return true;
    }

  }


  bool VrOptionsFile::load(VrOptions& options) {
    std::wstring folder = folderPath();

    if (folder.empty())
      return false;

    std::wstring path = folder + L"vr_options.ini";
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ,
      nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);

    if (file == INVALID_HANDLE_VALUE)
      return false;

    std::vector<char> buffer(MaxFileSize);
    DWORD read = 0;
    bool ok = ReadFile(file, buffer.data(), DWORD(buffer.size()), &read, nullptr);
    CloseHandle(file);

    if (!ok) {
      Logger::warn(str::format("VR: Could not read ", str::fromws(path.c_str())));
      return false;
    }

    vrParseOptions(std::string(buffer.data(), read), options);

    // 05/12 night (perf-0512): once a session, each saved key checked against what was taken
    static bool checked = false;

    if (!checked) {
      checked = true;
      selfCheck(std::string(buffer.data(), read), options);
    }

    // 12/11: the menu rows of these two crash-bisect toggles were removed; an ini with them at 0 would leave them off with no way back
    if (!options.netPose || !options.netNpcPhysics) {
      options.netPose = true;
      options.netNpcPhysics = true;
      Logger::info("VR: options: NetPose/NetNpcPhysics forced on (their menu rows were removed)");
    }

    return true;
  }


  bool VrOptionsFile::save(const VrOptions& options) {
    // 05/12 night (perf-0512): written at once (a temporary file put over the real one), or within 0.3 s of the last write: the last value
    // kept and written by flushPending
    std::lock_guard<std::mutex> lock(g_saveLock);
    auto now = std::chrono::steady_clock::now();

    if (g_lastWrite.time_since_epoch().count() && now - g_lastWrite < std::chrono::milliseconds(300)) {
      if (g_pending)
        g_coalesced++;

      g_pending = true;
      g_pendingOptions = options;
      return true;
    }

    g_pending = false;
    return writeNow(options, "a change in a menu");
  }


  void VrOptionsFile::flushPending() {
    std::lock_guard<std::mutex> lock(g_saveLock);

    if (!g_pending || std::chrono::steady_clock::now() - g_lastWrite < std::chrono::milliseconds(300))
      return;

    g_pending = false;
    writeNow(g_pendingOptions, "the last of a burst of changes");
  }

}
