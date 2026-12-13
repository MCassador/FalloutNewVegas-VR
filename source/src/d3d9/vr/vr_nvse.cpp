#include <windows.h>

#include <cctype>
#include <cstring>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_game_addresses.h"
#include "vr_nvse.h"
#include "vr_crash_log.h"
#include "vr_nvcoop_bridge.h"
#include "vr_perf_probe.h"

#include <algorithm>
#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace dxvk {

  // vr_climb.cpp: the main loop's hook (set once, from the first call)
  bool vrClimbEnsureLoop();

  namespace {

    // xNVSE's NVSEScriptInterface (nvse/PluginAPI.h), as FNVVRMC declares it
    struct ScriptInterface {
      void* CallFunction;
      void* GetFunctionParams;
      void* ExtractArgsEx;
      void* ExtractFormatStringArgs;
      bool  (*CallFunctionAlt)(void* script, void* callingObject, uint8_t argumentCount, ...);
      void* (*CompileScript)(const char* text);
    };

    // CallFunction: the script, the calling reference, its container, the result (an array element), the arguments
    using CallFunctionFn = bool (*)(void* script, void* callingObject, void* container, void* result, uint8_t argumentCount, ...);

    // An array element as the result: its number (or form) first, then its type (1 a number, 2 a form)
    struct Result {
      union {
        double number;
        void*  form;
      } value;
      uint8_t type;
      uint8_t padding[23];
    };

    ScriptInterface* g_script = nullptr;
    bool g_logged = false;

    ScriptInterface* script() {
      if (!g_script) {
        HMODULE bridge = GetModuleHandleA("FNVVR_Bridge.dll");
        auto get = bridge ? reinterpret_cast<void* (*)()>(GetProcAddress(bridge, "FnvvrNvseScript")) : nullptr;
        g_script = get ? static_cast<ScriptInterface*>(get()) : nullptr;

        if (!g_logged) {
          g_logged = true;
          Logger::info(g_script ? "VR: xNVSE's scripts are run through FNVVR_Bridge.dll"
                                : "VR: FNVVR_Bridge.dll (Data\\NVSE\\Plugins) is not loaded, the features with xNVSE's scripts are off");
        }
      }

      return g_script;
    }

    void* player() {
      return *reinterpret_cast<void* const*>(VrGame::Player);
    }

  }


  bool vrNvseAvailable() {
    ScriptInterface* s = script();
    return s && s->CompileScript && s->CallFunction && s->CallFunctionAlt;
  }


  // 12/11: the main loop's queue (see vr_nvse.h)
  namespace {
    thread_local bool t_onMainLoop = false;
    std::mutex g_loopLock;
    std::vector<std::pair<std::function<void()>, std::string>> g_loopQueue;
    std::mutex g_inventoryScriptsLock;
    std::unordered_set<void*> g_inventoryScripts;
    uint32_t g_loopQueued = 0;

    // Whether a script's text changes the player's inventory (or something it holds): the commands on the player or on the
    // reference passed in as rWho (the player, in all of ours but the NPCs', whose delay of a frame is harmless)
    bool changesInventory(const std::string& text) {
      std::string low = text;

      for (char& c : low)
        c = char(std::tolower(uint8_t(c)));

      static const char* const commands[] = { "additem", "removeitem", "equipitem", "unequipitem", "removeallitems", "equipitemalt", "unequipitemalt" };

      for (const char* prefix : { "player.", "rwho." }) {
        for (const char* command : commands) {
          if (low.find(std::string(prefix) + command) != std::string::npos)
            return true;
        }
      }

      return low.find("removeitemtarget") != std::string::npos;
    }

    bool inventoryScript(void* compiled) {
      std::lock_guard<std::mutex> lock(g_inventoryScriptsLock);
      return g_inventoryScripts.count(compiled) != 0;
    }
  }


  bool vrNvseOnMainLoopNow() {
    return t_onMainLoop;
  }


  void vrNvseRunOnMainLoop(std::function<void()> job, const char* what) {
    if (t_onMainLoop || !vrClimbEnsureLoop()) {
      job();
      return;
    }

    {
      std::lock_guard<std::mutex> lock(g_loopLock);
      g_loopQueue.emplace_back(std::move(job), what ? what : "?");
    }

    if (g_loopQueued++ < 40)
      Logger::info(str::format("VR: Inventory: ", what ? what : "?", " is run on the game's main loop, not here (the AI threads are not running there)"));
  }


  void vrNvseMainLoopBegin() {
    t_onMainLoop = true;
    std::vector<std::pair<std::function<void()>, std::string>> jobs;
    {
      std::lock_guard<std::mutex> lock(g_loopLock);
      jobs.swap(g_loopQueue);
    }

    // 06/12 (crash 0x00D5FDC8, Havok's free list broken earlier): checked here, after each job and at the end (vr_crash_log.cpp)
    vrHavokHeapWatch("the main loop's start (the game's frame and FNVVR's frame code since the last main loop)");

    for (auto& job : jobs) {
      job.first();
      vrHavokHeapWatch("after FNVVR's main-loop job", job.second.c_str());
    }
  }


  void vrNvseMainLoopEnd() {
    vrHavokHeapWatch("the main loop's end (FNVVR's main-loop systems: knife, melee, drivables, bullet time, climb...)");
    t_onMainLoop = false;
  }


  namespace {
    std::mutex g_scriptNamesLock;
    std::unordered_map<void*, std::string> g_scriptNames;

    // 21/11: each of our script calls timed, to its end (vr_perf_probe.cpp, "VR: Perf: our NVSE script calls")
    struct ScriptTiming {
      void*   compiled;
      int64_t start;
      explicit ScriptTiming(void* c) : compiled(c), start(vrPerfNow()) { }
      ~ScriptTiming() { vrCrashScriptLeave(); vrPerfScriptCall(compiled, vrPerfNow() - start); }   // 22/11: entered by traceScript
    };

    // What a compiled script does, for the crash log's trace: its text after the Begin line, first 120 characters
    void traceScript(void* compiled) {
      std::string name;
      {
        std::lock_guard<std::mutex> lock(g_scriptNamesLock);
        auto it = g_scriptNames.find(compiled);

        if (it != g_scriptNames.end())
          name = it->second;
      }
      vrCrashTrace("script", name.empty() ? "?" : name.c_str());
      vrCrashScriptEnter(name.empty() ? "?" : name.c_str());   // 22/11: left by ScriptTiming's end
    }
  }


  // 21/11: a compiled script's text after its Begin line, first 120 characters (the perf log)
  std::string vrNvseScriptText(void* compiled) {
    std::lock_guard<std::mutex> lock(g_scriptNamesLock);
    auto it = g_scriptNames.find(compiled);
    return it != g_scriptNames.end() ? it->second : std::string("?");
  }


  void* vrNvseCompile(const char* text) {
    ScriptInterface* s = script();
    void* compiled = s && s->CompileScript ? s->CompileScript(text) : nullptr;

    // 11/11 (plano A): a script that does not compile is named once (its variables and the lines after Begin),
    // so the failing one is not guessed
    if (!compiled && s && s->CompileScript && text) {
      static std::mutex failedLock;
      static std::unordered_map<std::string, int> failed;
      std::string all = text;
      bool first = false;
      {
        std::lock_guard<std::mutex> lock(failedLock);
        first = failed.size() < 200 && failed.emplace(all, 1).second;
      }

      if (first) {
        for (char& c : all) {
          if (c == '\n')
            c = ';';
        }

        Logger::warn(std::string("VR: NVSE: a script did not compile: ") + all.substr(0, 260));
      }
    }

    if (compiled && text && changesInventory(text)) {
      std::lock_guard<std::mutex> lock(g_inventoryScriptsLock);
      g_inventoryScripts.insert(compiled);
    }

    if (compiled && text) {
      std::string body = text;
      size_t begin = body.find("Begin ");
      size_t line = begin == std::string::npos ? std::string::npos : body.find('\n', begin);

      if (line != std::string::npos)
        body = body.substr(line + 1);

      for (char& c : body) {
        if (c == '\n')
          c = ';';
      }

      std::lock_guard<std::mutex> lock(g_scriptNamesLock);
      g_scriptNames[compiled] = body.substr(0, 120);
    }

    // 11/11 (passo 1, nvcoop-plano-nosso.md 2.8): New Vegas Co-op's host repeated on the friends what our scripts did to
    // our player (a script it didn't compile, refID 0/FF: AddItem/RemoveItem/EquipItem of the manual reload, magazines,
    // knife, loot, trade, Stimpak, the Titan's perk) and a guest refused our DisablePlayerControls: trusted as its own
    if (compiled)
      vrNvcoopTrustScript(compiled);

    return compiled;
  }


  bool vrNvseNumber(void* compiled, void* argument, double& value) {
    ScriptTiming timing(compiled);
    traceScript(compiled);
    ScriptInterface* s = script();

    if (!s || !s->CallFunction || !compiled || !player())
      return false;

    Result result;
    std::memset(&result, 0, sizeof(result));

    if (!reinterpret_cast<CallFunctionFn>(s->CallFunction)(compiled, player(), nullptr, &result, 1, argument) || result.type != 1)
      return false;

    value = result.value.number;
    return true;
  }


  bool vrNvseForm(void* compiled, void* argument, void*& form) {
    ScriptTiming timing(compiled);
    traceScript(compiled);
    ScriptInterface* s = script();
    form = nullptr;

    if (!s || !s->CallFunction || !compiled || !player())
      return false;

    Result result;
    std::memset(&result, 0, sizeof(result));

    if (!reinterpret_cast<CallFunctionFn>(s->CallFunction)(compiled, player(), nullptr, &result, 1, argument) || result.type != 2)
      return false;

    form = result.value.form;
    return form != nullptr;
  }


  bool vrNvseRun(void* compiled, void* argument) {
    if (compiled && !t_onMainLoop && inventoryScript(compiled) && vrClimbEnsureLoop()) {
      vrNvseRunOnMainLoop([compiled, argument] { vrNvseRun(compiled, argument); }, "an inventory script");
      return true;
    }

    ScriptTiming timing(compiled);
    traceScript(compiled);
    ScriptInterface* s = script();

    if (!s || !s->CallFunctionAlt || !compiled || !player())
      return false;

    return s->CallFunctionAlt(compiled, player(), 1, argument);
  }


  bool vrNvseRunNumbers(void* compiled, float a, float b, float c) {
    if (compiled && !t_onMainLoop && inventoryScript(compiled) && vrClimbEnsureLoop()) {
      vrNvseRunOnMainLoop([compiled, a, b, c] { vrNvseRunNumbers(compiled, a, b, c); }, "an inventory script");
      return true;
    }

    ScriptTiming timing(compiled);
    traceScript(compiled);
    ScriptInterface* s = script();

    if (!s || !s->CallFunctionAlt || !compiled || !player())
      return false;

    // A number argument is passed as its float's bits, as FNVVRMC does
    uint32_t x, y, z;
    std::memcpy(&x, &a, 4);
    std::memcpy(&y, &b, 4);
    std::memcpy(&z, &c, 4);
    return s->CallFunctionAlt(compiled, player(), 3, x, y, z);
  }


  bool vrNvseRunRefNumbers(void* compiled, void* reference, float a, float b, float c) {
    if (compiled && !t_onMainLoop && inventoryScript(compiled) && vrClimbEnsureLoop()) {
      vrNvseRunOnMainLoop([compiled, reference, a, b, c] { vrNvseRunRefNumbers(compiled, reference, a, b, c); }, "an inventory script");
      return true;
    }

    ScriptTiming timing(compiled);
    traceScript(compiled);
    ScriptInterface* s = script();

    if (!s || !s->CallFunctionAlt || !compiled || !player())
      return false;

    uint32_t x, y, z;
    std::memcpy(&x, &a, 4);
    std::memcpy(&y, &b, 4);
    std::memcpy(&z, &c, 4);
    return s->CallFunctionAlt(compiled, player(), 4, reference, x, y, z);
  }


  bool vrNvseFormRefNumbers(void* compiled, void* reference, float a, float b, float c, float d, void*& form) {
    ScriptTiming timing(compiled);
    traceScript(compiled);
    ScriptInterface* s = script();
    form = nullptr;

    if (!s || !s->CallFunction || !compiled || !player())
      return false;

    // A number argument is passed as its float's bits
    uint32_t w, x, y, z;
    std::memcpy(&w, &a, 4);
    std::memcpy(&x, &b, 4);
    std::memcpy(&y, &c, 4);
    std::memcpy(&z, &d, 4);

    Result result;
    std::memset(&result, 0, sizeof(result));

    if (!reinterpret_cast<CallFunctionFn>(s->CallFunction)(compiled, player(), nullptr, &result, 5, reference, w, x, y, z)
     || result.type != 2)
      return false;

    form = result.value.form;
    return form != nullptr;
  }


  bool vrNvseNumberRefNumbers(void* compiled, void* reference, float a, float b, float c, float d, double& value) {
    ScriptTiming timing(compiled);
    traceScript(compiled);
    ScriptInterface* s = script();

    if (!s || !s->CallFunction || !compiled || !player())
      return false;

    uint32_t w, x, y, z;
    std::memcpy(&w, &a, 4);
    std::memcpy(&x, &b, 4);
    std::memcpy(&y, &c, 4);
    std::memcpy(&z, &d, 4);

    Result result;
    std::memset(&result, 0, sizeof(result));

    if (!reinterpret_cast<CallFunctionFn>(s->CallFunction)(compiled, player(), nullptr, &result, 5, reference, w, x, y, z)
     || result.type != 1)
      return false;

    value = result.value.number;
    return true;
  }


  bool vrNvseRunRefRefNumber(void* compiled, void* first, void* second, float number) {
    if (compiled && !t_onMainLoop && inventoryScript(compiled) && vrClimbEnsureLoop()) {
      vrNvseRunOnMainLoop([compiled, first, second, number] { vrNvseRunRefRefNumber(compiled, first, second, number); }, "an inventory script");
      return true;
    }

    ScriptTiming timing(compiled);
    traceScript(compiled);
    ScriptInterface* s = script();

    if (!s || !s->CallFunctionAlt || !compiled || !player())
      return false;

    uint32_t n;
    std::memcpy(&n, &number, 4);
    return s->CallFunctionAlt(compiled, player(), 3, first, second, n);
  }


  bool vrNvseString(void* compiled, void* argument, std::string& text) {
    ScriptTiming timing(compiled);
    traceScript(compiled);
    ScriptInterface* s = script();
    text.clear();

    if (!s || !s->CallFunction || !compiled || !player())
      return false;

    Result result;
    std::memset(&result, 0, sizeof(result));

    // A string element (its type 3 or 4 by the interface's version): its text first
    if (!reinterpret_cast<CallFunctionFn>(s->CallFunction)(compiled, player(), nullptr, &result, 1, argument)
     || (result.type != 3 && result.type != 4) || !result.value.form)
      return false;

    auto chars = static_cast<const char*>(result.value.form);

    for (uint32_t i = 0; i < 256; i++) {
      if (IsBadReadPtr(chars + i, 1) || !chars[i])
        break;

      text += chars[i];
    }

    return !text.empty();
  }


  bool vrNvseOnMainLoop(void (*loop)()) {
    HMODULE bridge = GetModuleHandleA("FNVVR_Bridge.dll");
    auto set = bridge ? reinterpret_cast<bool (*)(void (*)())>(GetProcAddress(bridge, "FnvvrSetMainLoop")) : nullptr;
    return set && set(loop);
  }

  // 12/11: the inventory gate (see vr_nvse.h)
  namespace {
    std::atomic<bool>     g_invMenuOpen { false };
    std::atomic<bool>     g_invDeferred { false };
    std::atomic<bool>     g_invBurst    { false };
    std::atomic<uint64_t> g_invRanAt    { 0 };
    std::atomic<uint64_t> g_invOpenedAt { 0 };
    std::mutex            g_invWhyLock;
    std::string           g_invWhy;
    uint32_t              g_invBursts   = 0;
  }

  void vrInventoryGate(bool menuOpen) {
    bool was = g_invMenuOpen.exchange(menuOpen);

    if (was && !menuOpen) {
      // All the menus closed: what was held back runs now; the burst is over
      g_invOpenedAt = GetTickCount64();

      if (g_invBurst.exchange(false))
        Logger::info("VR: Inventory: all menus closed, what was deferred runs now");
    }
  }

  bool vrInventoryMenuOpen() {
    return g_invMenuOpen.load();
  }

  bool vrInventoryDefer(const char* what) {
    if (!g_invMenuOpen.load())
      return false;

    g_invDeferred = true;

    {
      std::lock_guard<std::mutex> lock(g_invWhyLock);
      g_invWhy = what ? what : "?";
    }

    if (!g_invBurst.exchange(true) && g_invBursts++ < 200)
      Logger::info(str::format("VR: Inventory change deferred while a menu is open (", what ? what : "?", ")"));

    return true;
  }

  void vrInventoryRan(const char* what) {
    g_invRanAt = GetTickCount64();
    g_invDeferred = false;
    {
      std::lock_guard<std::mutex> lock(g_invWhyLock);
      g_invWhy = what ? what : "?";
    }
  }

  bool vrInventoryPending(std::string* why) {
    uint64_t now = GetTickCount64();
    bool pending = false;
    const char* kind = "";

    if (g_invMenuOpen.load()) {
      pending = true;
      kind = "a menu is open";
    } else if (g_invDeferred.load() && now - g_invOpenedAt.load() < 600) {
      // Held back by the last menu and not run yet (what was due runs on the first frame after the menus close: 0.6 s
      // to do it, then it is taken as nothing to do)
      pending = true;
      kind = "deferred by the last menu, not run yet";
    } else if (now - g_invRanAt.load() < 1000 && g_invRanAt.load()) {
      pending = true;
      kind = "one made less than 1 s ago";
    }

    if (pending && why) {
      std::lock_guard<std::mutex> lock(g_invWhyLock);
      *why = str::format(kind, g_invWhy.empty() ? "" : " (", g_invWhy, g_invWhy.empty() ? "" : ")");
    }

    return pending;
  }

}
