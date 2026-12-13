// 12/11 (user: "make these 3 kinds of Pip-Boy built in, without needing those mods"): what Pip-Boy Selection Menu -
// Dynamic Edition (with ShowOff NVSE) and the local "FNVVR Pip-Boys na mochila" did, done by FNVVR itself:
//  - on every game loaded, each Pip-Boy armour known (Pip-Boy 3000 and Pimp-Boy 3 Billion of FalloutNV.esm; the Tin
//    Cast Pip-Boy 3000 and the Pip-Boy 2500 when their plugins are loaded) made playable (seen in Apparel) and put in
//    the inventory if missing (once the player wears a Pip-Boy: not before Doc Mitchell gives one); one script each,
//    so one failing does not stop the others
//  - every second: the Pip-Boy worn looked at (its changes logged); a Pip-Boy worn with the left hand bare, or with
//    another Pip-Boy glove (the Pimp-Boy's of the Selection Menu, whose first-person model is missing; the Tin's, a
//    first-person-only model), gets the vanilla Pip-Boy Glove (00025B83): the hand is then drawn, held models too
//  - no Pip-Boy worn for 1 s (taken off in Apparel): the last one worn put back on
// 12/11 (user: "the Pip-Boys must not be listed apart in Apparel: can't it be done as the Select Pip-Boy did?"): the
// Pip-Boys are no longer made playable (kept hidden from Apparel, as in vanilla: the not-playable flag set again for this
// session if it was cleared); the player carries exactly one "[ Trocar Pip-Boy ]" (FNVVRPipBoySelector, 000F00 of
// "FNVVR - Pip-Boys.esp": playable, no slots), put in his inventory at each load; equipped from Apparel it is taken off
// again at once (kept in the inventory) and the VR panel of the Pip-Boys carried opens (vr_pipboy_select.cpp)
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include <windows.h>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_game_addresses.h"
#include "vr_game_memory.h"
#include "vr_nvse.h"
#include "vr_pipboy_select.h"
#include "vr_pipboy_share.h"

namespace dxvk {

  namespace {
    struct PipModel {
      const char* plugins[2];  // looked for in this order (the first loaded is used)
      uint32_t    id;          // its id in the plugin (without the load index)
      const char* label;
    };

    // EditorIDs PipBoy, PimpBoy (FalloutNV.esm), PipBoyTin (000ADD), PipBoy2500 (000ADE), LilPip3000 (000DBA): the three last in the user's own
    // merged pack (FNVVR - Pip-Boys.esp, the same records and ids) first, else in their own mods' plugins
    constexpr PipModel Models[] = {
      { { "FalloutNV.esm",        nullptr },                   0x015038, "Pip-Boy 3000" },
      { { "FalloutNV.esm",        nullptr },                   0x11BACB, "Pimp-Boy 3 Billion" },
      { { "FNVVR - Pip-Boys.esp", "PipBoyTinStandalone.esp" }, 0x000ADD, "Tin Cast Pip-Boy 3000" },
      { { "FNVVR - Pip-Boys.esp", "pipboy2500-PSMFE.esp" },    0x000ADE, "Pip-Boy 2500" },
      // 23/11: Lil-Pip 3000 (TNW, EditorID LilPip3000, 000DBA; wrist-worn, so no hand-held table entry): in the pack too
      { { "FNVVR - Pip-Boys.esp", "TNWLilPip3000.esp" },       0x000DBA, "Lil-Pip 3000" },
    };
    constexpr size_t ModelCount = sizeof(Models) / sizeof(Models[0]);

    constexpr uint32_t VanillaGloveId  = 0x00025B83;

    // TESObjectARMO's TESBipedModelForm at +0x70: its parts at +0x74, its flags at +0x78 (0x40: not playable)
    constexpr uintptr_t ArmorBipedParts = 0x74;
    constexpr uintptr_t ArmorBipedFlags = 0x78;
    constexpr uint32_t  BipedLeftHand   = 0x08;
    constexpr uint8_t   FlagNotPlayable = 0x40;

    // The give: per model its script (and the plugin it was compiled for), its last result (-1 not run yet), its tries
    struct GiveState {
      void*       script = nullptr;
      const char* plugin = nullptr;
      bool        tried  = false;
      int         result = -1;
      int         tries  = 0;
      bool        done   = false;
    };

    GiveState g_give[ModelCount];
    double    g_giveWait = 4.0;

    // 12/11: "[ Trocar Pip-Boy ]": its plugin and id; its script (fI 0: taken off if worn, 1 if so; fI 1: exactly one
    // carried); when it is looked at next (worn: every 0.1 s; carried: at the load, then every 15 s); its last results
    constexpr const char* SelectorPlugin = "FNVVR - Pip-Boys.esp";
    constexpr uint32_t    SelectorId     = 0x000F00;
    void*    g_selScript    = nullptr;
    bool     g_selTried     = false;
    double   g_selWornWait  = 4.0;
    double   g_selCountWait = 4.0;
    int      g_selCountWas  = -1;
    int      g_selWornWas   = -1;
    uint32_t g_selOpened    = 0;

    // The watch
    void*  g_slotScript  = nullptr;
    void*  g_equipScript = nullptr;
    bool   g_watchTried  = false;
    double g_watchWait   = 3.0;
    void*  g_seenPip     = nullptr;
    bool   g_seenAny     = false;
    void*  g_seenLeft    = nullptr;
    void*  g_lastPip     = nullptr;
    double g_noneFor     = 0.0;
    bool   g_noneSeen    = false;
    double g_sinceWatch  = 0.0;
    int    g_reequipFails = 0;
    int    g_gloveFails   = 0;
    void*  g_gloveFailPip = nullptr;

    uintptr_t playerRef() {
      return VrGameMemory::readable(VrGame::Player, sizeof(uintptr_t)) ? *reinterpret_cast<const uintptr_t*>(VrGame::Player) : 0;
    }

    uint8_t* formById(uint32_t id) {
      using FormByIdFn = void* (__cdecl*)(uint32_t id);
      static const bool usable = VrGameMemory::matches(VrGame::FormById, VrGame::FormByIdPrologue, sizeof(VrGame::FormByIdPrologue));
      return usable && id ? static_cast<uint8_t*>(reinterpret_cast<FormByIdFn>(VrGame::FormById)(id)) : nullptr;
    }

    bool isArmour(const void* form) {
      auto bytes = static_cast<const uint8_t*>(form);
      return bytes && VrGameMemory::readable(reinterpret_cast<uintptr_t>(bytes), ArmorBipedFlags + 1)
        && bytes[VrGame::FormType] == VrGame::FormTypeArmor;
    }

    uint32_t formIdOf(const void* form) {
      auto bytes = static_cast<const uint8_t*>(form);
      return bytes && VrGameMemory::readable(reinterpret_cast<uintptr_t>(bytes), VrGame::FormId + 4)
        ? *reinterpret_cast<const uint32_t*>(bytes + VrGame::FormId) : 0u;
    }

    std::string formName(const void* form) {
      auto bytes = static_cast<const uint8_t*>(form);

      if (!bytes || !VrGameMemory::readable(reinterpret_cast<uintptr_t>(bytes), 0x40))
        return std::string();

      const char* name = *reinterpret_cast<const char* const*>(bytes + 0x34);
      return name && VrGameMemory::readable(reinterpret_cast<uintptr_t>(name), 1) ? std::string(name, strnlen(name, 96)) : std::string();
    }

    std::string describe(const void* form) {
      if (!form)
        return "none";

      char id[16] = { };
      std::snprintf(id, sizeof(id), "%08X", formIdOf(form));
      std::string name = formName(form);
      return str::format("'", name.empty() ? std::string("?") : name, "' (", id, ")");
    }

    // A loaded plugin's load index by its file name (TESDataHandler's ModList: the count at +0x218, ModInfo* from
    // +0x21C; ModInfo's name at +0x20, its index at +0x40C), -1 if it is not loaded
    int32_t pluginIndex(const char* file) {
      constexpr uintptr_t ModCount = 0x218, Mods = 0x21C, ModName = 0x20, ModIndex = 0x40C;

      if (!VrGameMemory::readable(VrGame::DataHandler, sizeof(uintptr_t)))
        return -1;

      uintptr_t data = *reinterpret_cast<const uintptr_t*>(VrGame::DataHandler);

      if (!data || !VrGameMemory::readable(data + ModCount, 4 + 0xFF * 4))
        return -1;

      uint32_t count = std::min<uint32_t>(*reinterpret_cast<const uint32_t*>(data + ModCount), 0xFF);

      for (uint32_t i = 0; i < count; i++) {
        uintptr_t mod = *reinterpret_cast<const uintptr_t*>(data + Mods + 4 * i);

        if (!mod || !VrGameMemory::readable(mod, ModIndex + 1))
          continue;

        const char* name = reinterpret_cast<const char*>(mod + ModName);

        if (strnlen(name, 0x104) < 0x104 && !_stricmp(name, file)) {
          uint8_t at = *reinterpret_cast<const uint8_t*>(mod + ModIndex);
          return at < 0xFF ? int32_t(at) : int32_t(i);
        }
      }

      return -1;
    }

    // The model's plugin loaded (the first of its list), null if none
    const char* modelPlugin(size_t i) {
      for (const char* plugin : Models[i].plugins) {
        if (plugin && pluginIndex(plugin) >= 0)
          return plugin;
      }

      return nullptr;
    }

    std::string pluginList(size_t i) {
      return Models[i].plugins[1] ? str::format(Models[i].plugins[0], " nor ", Models[i].plugins[1]) : std::string(Models[i].plugins[0]);
    }

    uint8_t* modelForm(size_t i) {
      const char* plugin = modelPlugin(i);
      int32_t index = plugin ? pluginIndex(plugin) : -1;
      return index < 0 ? nullptr : formById((uint32_t(index) << 24) | Models[i].id);
    }

    // Another Pip-Boy glove than the vanilla one: a non-playable armour of the left hand alone, named a Pip-Boy's glove
    bool otherPipGlove(const void* form) {
      if (!isArmour(form) || formIdOf(form) == VanillaGloveId)
        return false;

      auto bytes = static_cast<const uint8_t*>(form);
      uint32_t parts = *reinterpret_cast<const uint32_t*>(bytes + ArmorBipedParts);
      uint8_t  flags = bytes[ArmorBipedFlags];
      std::string name = formName(form);

      for (char& c : name)
        c = char(std::tolower(uint8_t(c)));

      return parts == BipedLeftHand && (flags & FlagNotPlayable)
        && name.find("glove") != std::string::npos
        && (name.find("pip") != std::string::npos || name.find("pimp") != std::string::npos);
    }

    void compileGive(size_t i, const char* plugin) {
      // Names already proven in the game's compiler (rWho iM rR iVal rP: the Titan's and the flare's scripts); 12/11: no
      // longer made playable (hidden from Apparel, as in vanilla: "[ Trocar Pip-Boy ]" switches them)
      std::string text = std::string("ref rWho\nint iM\nref rR\nint iVal\nref rP\nBegin Function { rWho }\n")
        + "set iM to GetModIndex \"" + plugin + "\"\n"
        + "if iM >= 255\nSetFunctionValue 5\nreturn\nendif\n"
        + "set rR to BuildRef iM " + std::to_string(Models[i].id) + "\n"
        + "if IsFormValid rR == 0\nSetFunctionValue 3\nreturn\nendif\n"
        + "set iVal to rWho.GetItemCount rR\n"
        + "if iVal > 0\nSetFunctionValue 1\nreturn\nendif\n"
        + "set rP to rWho.GetEquippedObject 6\n"
        + "if rP\nrWho.AddItem rR 1 1\nSetFunctionValue 2\nreturn\nendif\n"
        + "SetFunctionValue 4\nEnd\n";
      g_give[i].script = vrNvseCompile(text.c_str());
    }

    void giveTick(float dt) {
      bool pending = false;

      for (size_t i = 0; i < ModelCount; i++)
        pending |= !g_give[i].done;

      if (!pending)
        return;

      g_giveWait -= dt;

      if (g_giveWait > 0.0)
        return;

      // 12/11 (crash in the inventory menu with the Pip-Boy open: a freed entry): no AddItem nor flag change under a menu
      if (vrInventoryDefer("Pip-Boy kit: Pip-Boys given and their not-playable flag")) {
        g_giveWait = 0.0;
        return;
      }

      g_giveWait = 10.0;
      uintptr_t player = playerRef();

      if (!player || !vrNvseAvailable())
        return;

      for (size_t i = 0; i < ModelCount; i++) {
        GiveState& g = g_give[i];

        if (g.done)
          continue;

        // A plugin not loaded: nothing to compile nor run
        const char* plugin = modelPlugin(i);

        if (!plugin) {
          g.done = true;
          Logger::info(str::format("VR: Pip-Boy: ", Models[i].label, ": its plugin (", pluginList(i), ") is not loaded, skipped"));
          continue;
        }

        // Compiled again if another plugin has it now
        if (g.tried && g.plugin != plugin) {
          g.tried  = false;
          g.script = nullptr;
        }

        if (!g.tried) {
          g.tried  = true;
          g.plugin = plugin;
          compileGive(i, plugin);

          Logger::info(str::format("VR: Pip-Boy: ", Models[i].label, " (from ", plugin, "): its script ",
            g.script ? "compiled (given if missing; kept hidden from Apparel)" : "did NOT compile (not given)"));
        }

        uint8_t* form = modelForm(i);
        double result = -1.0;
        bool ran = g.script && vrNvseNumber(g.script, reinterpret_cast<void*>(player), result);
        int r = ran ? int(result + 0.5) : -1;

        // 12/11 (user: not listed apart in Apparel): kept not playable (an earlier FNVVR made them playable this session)
        std::string playable;

        if (isArmour(form)) {
          if (!(form[ArmorBipedFlags] & FlagNotPlayable)) {
            form[ArmorBipedFlags] |= FlagNotPlayable;
            playable = "made NOT playable again (hidden from Apparel; \"[ Trocar Pip-Boy ]\" switches it)";
          } else {
            playable = "not playable (hidden from Apparel, as in vanilla)";
          }
        } else {
          playable = "its form not found by FNVVR";
        }

        if (!ran && g.script && ++g.tries < 5)
          continue;

        if (r == 2)
          vrInventoryRan("Pip-Boy put in the inventory");

        if (r == 4) {
          // No Pip-Boy worn yet (a new game before Doc Mitchell's): looked at again in 10 s, logged once
          if (g.result != 4)
            Logger::info(str::format("VR: Pip-Boy: ", Models[i].label, " ", playable, "; not given: no Pip-Boy worn yet (looked at again every 10 s)"));

          g.result = r;
          continue;
        }

        g.result = r;
        g.done   = true;
        Logger::info(str::format("VR: Pip-Boy: ", Models[i].label, " ", describe(form), ": ", playable, "; ",
          r == 1 ? "carried already"
        : r == 2 ? "it was missing: put in the inventory (Apparel)"
        : r == 3 ? "its form was not found at its id (another version of the plugin?)"
        : r == 5 ? "its plugin is not loaded"
        : !g.script ? "its script did not compile: not given"
                    : "its script could not run (5 tries): not given this game"));
      }
    }

    bool compileWatch() {
      if (g_watchTried)
        return g_slotScript && g_equipScript;

      g_watchTried = true;
      g_slotScript = vrNvseCompile("ref rWho\nfloat fI\nfloat fB\nfloat fC\nfloat fD\nint i\nref rItem\n"
        "Begin Function { rWho, fI, fB, fC, fD }\nset i to fI\nset rItem to rWho.GetEquippedObject i\nSetFunctionValue rItem\nEnd\n");
      // fN 1: added first if not carried; 0: only if carried
      g_equipScript = vrNvseCompile("ref rWho\nref rPipNew\nfloat fN\nint iVal\nBegin Function { rWho, rPipNew, fN }\n"
        "set iVal to rWho.GetItemCount rPipNew\nif iVal < 1\nif fN\nrWho.AddItem rPipNew 1 1\nelse\nreturn\nendif\nendif\n"
        "rWho.EquipItem rPipNew 0 1\nEnd\n");
      Logger::info(str::format("VR: Pip-Boy: the watch's scripts (the slots worn, equip) ",
        g_slotScript && g_equipScript ? "compiled: the Pip-Boy worn and the left hand looked at every second"
                                      : str::format("did NOT compile (slots ", g_slotScript != nullptr, ", equip ", g_equipScript != nullptr,
                                                    "): no glove nor Pip-Boy put back by FNVVR")));
      return g_slotScript && g_equipScript;
    }

    void* slot(uintptr_t player, int index) {
      void* form = nullptr;
      return vrNvseFormRefNumbers(g_slotScript, reinterpret_cast<void*>(player), float(index), 0.0f, 0.0f, 0.0f, form) ? form : nullptr;
    }

    // 12/11 (co-op: his Pip-Boy as he has it): the Pip-Boy each other player's character wears here, by its model's key
    struct WornKey {
      uintptr_t actor = 0;
      uint32_t  hash  = 0;
      uint32_t  form  = 0;
      DWORD     at    = 0;
    };

    std::vector<WornKey> g_wornKeys;

    bool carried(const void* form) {
      return isArmour(form);
    }

    // 12/11: "[ Trocar Pip-Boy ]": compiled once (fI 0: worn? taken off; fI 1: exactly one carried, once a Pip-Boy is worn)
    bool compileSelector() {
      if (g_selTried)
        return g_selScript != nullptr;

      g_selTried = true;
      std::string text = std::string("ref rWho\nfloat fI\nfloat fB\nfloat fC\nfloat fD\nint iM\nref rR\nint iVal\nref rP\n"
          "Begin Function { rWho, fI, fB, fC, fD }\n")
        + "set iM to GetModIndex \"" + SelectorPlugin + "\"\n"
        + "if iM >= 255\nSetFunctionValue 5\nreturn\nendif\n"
        + "set rR to BuildRef iM " + std::to_string(SelectorId) + "\n"
        + "if IsFormValid rR == 0\nSetFunctionValue 3\nreturn\nendif\n"
        + "if fI < 1\n"
        + "set iVal to rWho.GetEquipped rR\n"
        + "if iVal\nrWho.UnequipItem rR 0 1\nSetFunctionValue 1\nreturn\nendif\n"
        + "SetFunctionValue 0\nreturn\nendif\n"
        + "set iVal to rWho.GetItemCount rR\n"
        + "if iVal == 1\nSetFunctionValue 11\nreturn\nendif\n"
        + "if iVal < 1\n"
        + "set rP to rWho.GetEquippedObject 6\n"
        + "if rP\nrWho.AddItem rR 1 1\nSetFunctionValue 10\nreturn\nendif\n"
        + "SetFunctionValue 4\nreturn\nendif\n"
        + "set iVal to iVal - 1\n"
        + "rWho.RemoveItem rR iVal 1\n"
        + "set iVal to iVal + 20\n"
        + "SetFunctionValue iVal\nEnd\n";
      g_selScript = vrNvseCompile(text.c_str());
      Logger::info(str::format("VR: Pip-Boy: \"[ Trocar Pip-Boy ]\" (", SelectorPlugin, " 000F00): its script ",
        g_selScript ? "compiled: one carried at each load; equipped from Apparel it is taken off at once and the VR panel of the Pip-Boys opens"
                    : "did NOT compile: no \"[ Trocar Pip-Boy ]\", no way to switch Pip-Boys in this session"));
      return g_selScript != nullptr;
    }

    void selectorTick(float dt) {
      g_selWornWait  -= dt;
      g_selCountWait -= dt;

      if (g_selWornWait > 0.0 && g_selCountWait > 0.0)
        return;

      // 12/11: no UnequipItem / AddItem / RemoveItem under a menu (equipped from Apparel: taken off once the menus close)
      if (vrInventoryDefer("Pip-Boy kit: \"[ Trocar Pip-Boy ]\" taken off / carried once")) {
        g_selWornWait  = std::min(g_selWornWait, 0.0);
        g_selCountWait = std::min(g_selCountWait, 0.0);
        return;
      }

      uintptr_t player = playerRef();

      if (!player || !vrNvseAvailable() || !compileSelector())
        return;

      // Equipped from Apparel: taken off at once, the panel asked
      if (g_selWornWait <= 0.0) {
        g_selWornWait = 0.1;
        double result = -1.0;
        int r = vrNvseNumberRefNumbers(g_selScript, reinterpret_cast<void*>(player), 0.0f, 0.0f, 0.0f, 0.0f, result) ? int(result + 0.5) : -1;

        if (r == 1) {
          vrInventoryRan("[ Trocar Pip-Boy ] taken off");
          g_selOpened++;
          Logger::info(str::format("VR: Pip-Boy: \"[ Trocar Pip-Boy ]\" equipped (Apparel): taken off again at once (kept in the inventory), the VR panel of the Pip-Boys asked (",
            g_selOpened, " time(s) this load)"));
          vrPipBoySelectRequest("Apparel: [ Trocar Pip-Boy ] equipped");
        } else if (r != g_selWornWas && r != 0) {
          Logger::info(str::format("VR: Pip-Boy: \"[ Trocar Pip-Boy ]\" not looked at: ",
            r == 5 ? str::format(SelectorPlugin, " is not loaded") : r == 3 ? std::string("no form 000F00 in its plugin (an older FNVVR - Pip-Boys.esp?)")
                                                                   : std::string("its script did not run"),
            " (looked at again in 30 s)"));
        }

        // Its plugin or form missing: looked at again in 30 s, not every 0.1 s
        if (r == 5 || r == 3 || r < 0)
          g_selWornWait = 30.0;

        g_selWornWas = r;
      }

      // Exactly one carried
      if (g_selCountWait <= 0.0) {
        g_selCountWait = 15.0;
        double result = -1.0;
        int r = vrNvseNumberRefNumbers(g_selScript, reinterpret_cast<void*>(player), 1.0f, 0.0f, 0.0f, 0.0f, result) ? int(result + 0.5) : -1;

        if (r == 10 || r >= 20)
          vrInventoryRan("[ Trocar Pip-Boy ] count fixed");

        if (r != g_selCountWas || r == 10 || r >= 20) {
          Logger::info(str::format("VR: Pip-Boy: \"[ Trocar Pip-Boy ]\": ",
            r == 11 ? std::string("carried (one)")
          : r == 10 ? std::string("it was missing: put in the inventory (Apparel)")
          : r >= 20 ? str::format("carried ", r - 20 + 1, " times: ", r - 20, " removed (one kept)")
          : r == 4  ? std::string("not given yet: no Pip-Boy worn (looked at again every 15 s)")
          : r == 5  ? str::format(SelectorPlugin, " is not loaded")
          : r == 3  ? std::string("no form 000F00 in its plugin (an older FNVVR - Pip-Boys.esp?)")
                    : std::string("its script did not run")));
        }

        g_selCountWas = r;
      }
    }

    void watchTick(float dt) {
      g_watchWait -= dt;
      g_sinceWatch += dt;

      if (g_watchWait > 0.0)
        return;

      // 12/11: no EquipItem (the Pip-Boy put back, its glove) under a menu
      if (vrInventoryDefer("Pip-Boy kit: Pip-Boy / glove re-equip")) {
        g_watchWait  = 0.0;
        g_sinceWatch = 0.0;
        return;
      }

      double step = g_sinceWatch;
      g_sinceWatch = 0.0;
      g_watchWait  = 1.0;
      uintptr_t player = playerRef();

      if (!player || !vrNvseAvailable() || !compileWatch())
        return;

      void* pip  = slot(player, 6);
      void* left = slot(player, 3);
      pip = carried(pip) ? pip : nullptr;

      if (!g_seenAny || pip != g_seenPip) {
        Logger::info(str::format("VR: Pip-Boy: worn now: ", describe(pip), g_seenAny ? str::format(" (was ", describe(g_seenPip), ")") : std::string(" (first look after the load)"),
          "; the left hand's slot: ", describe(left)));
        g_seenPip = pip;
        g_seenAny = true;
        g_reequipFails = 0;
      }

      // No Pip-Boy worn for 1 s: the last one put back on (only if still carried)
      if (pip) {
        g_lastPip   = pip;
        g_noneFor   = 0.0;
        g_noneSeen  = false;
      } else if (g_lastPip && g_reequipFails < 3) {
        // Counted from the first look without one
        g_noneFor  = g_noneSeen ? g_noneFor + step : 0.0;
        g_noneSeen = true;

        if (g_noneFor >= 1.0) {
          vrInventoryRan("Pip-Boy put back on");
          vrNvseRunRefRefNumber(g_equipScript, reinterpret_cast<void*>(player), g_lastPip, 0.0f);
          void* now = slot(player, 6);
          bool ok = now == g_lastPip;
          g_reequipFails = ok ? 0 : g_reequipFails + 1;
          Logger::info(str::format("VR: Pip-Boy: none worn for ", g_noneFor, " s: the last one, ", describe(g_lastPip), ", put back on: ",
            ok ? "worn again" : str::format("NOT worn (the slot has ", describe(now), "; not carried any more?)",
              g_reequipFails >= 3 ? ", given up until a Pip-Boy is worn again" : "")));

          if (ok) {
            g_seenPip = now;
            pip = now;
          }

          g_noneFor  = 0.0;
          g_noneSeen = false;
        }
      }

      if (left != g_seenLeft) {
        if (pip)
          Logger::info(str::format("VR: Pip-Boy: the left hand's slot now ", describe(left), " (was ", describe(g_seenLeft), ")"));

        g_seenLeft = left;
      }

      // A Pip-Boy worn: the left hand with the vanilla glove (a bare slot, or another Pip-Boy's glove)
      if (!pip)
        return;

      if (pip != g_gloveFailPip) {
        g_gloveFailPip = pip;
        g_gloveFails   = 0;
      }

      bool bare  = left == nullptr;
      bool other = !bare && otherPipGlove(left);

      if ((!bare && !other) || g_gloveFails >= 3)
        return;

      uint8_t* glove = formById(VanillaGloveId);

      if (!isArmour(glove))
        return;

      vrInventoryRan("Pip-Boy glove put on");
      vrNvseRunRefRefNumber(g_equipScript, reinterpret_cast<void*>(player), glove, 1.0f);
      void* now = slot(player, 3);
      bool ok = now == glove;
      g_gloveFails = ok ? 0 : g_gloveFails + 1;
      g_seenLeft = now;
      Logger::info(str::format("VR: Pip-Boy: ", describe(pip), " worn with ",
        bare ? std::string("the left hand bare (no glove)") : str::format("another Pip-Boy's glove ", describe(left), " (its first-person model missing or first-person only)"),
        ": the vanilla Pip-Boy Glove (00025B83) put on the left hand: ",
        ok ? "worn now (the hand is drawn)" : str::format("NOT worn (the slot has ", describe(now), ")",
          g_gloveFails >= 3 ? ", given up for this Pip-Boy" : "")));
    }
  }


  void vrPipBoyKitReset() {
    for (GiveState& g : g_give) {
      g.result = -1;
      g.tries  = 0;
      g.done   = false;
    }

    g_giveWait      = 4.0;
    g_watchWait     = 3.0;
    g_seenPip       = nullptr;
    g_seenAny       = false;
    g_seenLeft      = nullptr;
    g_lastPip       = nullptr;
    g_noneFor       = 0.0;
    g_noneSeen      = false;
    g_sinceWatch    = 0.0;
    g_reequipFails  = 0;
    g_gloveFails    = 0;
    g_gloveFailPip  = nullptr;
    g_wornKeys.clear();
    g_selWornWait   = 4.0;
    g_selCountWait  = 4.0;
    g_selCountWas   = -1;
    g_selWornWas    = -1;
    g_selOpened     = 0;
  }


  namespace {
    std::atomic<double> g_kitDt { 0.0 };
    std::atomic<bool>   g_kitQueued { false };
  }


  // 12/11 (a crash on an AI thread walking the player's inventory, 86 ms after the Titan's exit script; the kit's scripts look at it
  // and change it (AddItem, UnequipItem, RemoveItem) from the frame, every 110 ms): the whole kit runs on the game's main loop,
  // where the AI threads are not running
  void vrPipBoyKitTick(bool live, float dt) {
    if (!live)
      return;

    double was = g_kitDt.load();
    while (!g_kitDt.compare_exchange_weak(was, was + dt)) { }

    if (g_kitQueued.exchange(true))
      return;

    vrNvseRunOnMainLoop([] {
      g_kitQueued = false;
      float step = float(g_kitDt.exchange(0.0));
      giveTick(step);
      watchTick(step);
      selectorTick(step);
    }, "the Pip-Boy kit");
  }


  uint32_t vrPipBoyWornKeyHash(uintptr_t actor) {
    if (!actor)
      return 0;

    DWORD now = GetTickCount();
    WornKey* known = nullptr;

    for (WornKey& k : g_wornKeys) {
      if (k.actor == actor)
        known = &k;
    }

    if (known && now - known->at < 2000)
      return known->hash;

    if (!vrNvseAvailable() || !compileWatch())
      return known ? known->hash : 0;

    void* pip = slot(actor, 6);
    pip = carried(pip) ? pip : nullptr;
    uint32_t form = formIdOf(pip);
    uint32_t hash = pip ? vrPipBoyModelKeyHash(form) : 0;

    if (!known) {
      if (g_wornKeys.size() >= 8)
        g_wornKeys.erase(g_wornKeys.begin());

      g_wornKeys.push_back(WornKey());
      known = &g_wornKeys.back();
      known->actor = actor;
      known->form  = ~0u;
    }

    if (form != known->form)
      Logger::info(str::format("VR: Net: his Pip-Boy: his character here wears ", describe(pip), ", its model's key hash ", std::hex, hash,
        hash ? "" : " (none: his place for it is not applied)"));

    known->hash = hash;
    known->form = form;
    known->at   = now;
    return hash;
  }


  // The VR menu's switcher equipped another: looked at on the next frame (its glove)
  void vrPipBoyKitPoke() {
    g_watchWait = std::min(g_watchWait, 0.0);
  }

}
