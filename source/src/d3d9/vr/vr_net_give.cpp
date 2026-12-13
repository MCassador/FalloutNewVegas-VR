// 13/11 (user, co-op: "make an item-sharing system so I can GIVE things to him"): see vr_net_give.h. The packets ride FNVVR's
// own channel (vr_net.cpp: vrNetGiveSendTo / vrNetGiveHeard); every game change (RemoveItem, AddItem, picking the held item
// up) runs on the game's main loop (vrNetGiveOnMainLoop). Every step logged ("VR: Net: give: ...").
#include <algorithm>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include <windows.h>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_game_addresses.h"
#include "vr_game_memory.h"
#include "vr_net.h"
#include "vr_net_give.h"
#include "vr_nvcoop_bridge.h"
#include "vr_nvse.h"

namespace dxvk {

  namespace {

    enum GiveStep : uint8_t { StepOffer = 1, StepAccept = 2, StepRefuse = 3, StepCommit = 4, StepAdded = 5, StepCancel = 6 };
    enum GiveReason : uint8_t { ReasonNone = 0, ReasonUnknown = 1, ReasonNotReady = 2, ReasonProtocol = 3, ReasonNotAdded = 4 };
    enum GiveHow : uint8_t { HowMenu = 0, HowHand = 1 };

#pragma pack(push, 1)
    struct GivePacket {
      uint32_t magic;
      uint8_t  protocol;
      uint8_t  step;
      uint8_t  how;
      uint8_t  reason;
      uint32_t id;
      uint32_t form;       // the giver's form id (its plugin's index in the giver's load order)
      int32_t  count;
      char     plugin[48]; // that plugin's file name: the receiver finds its own index by it
    };
#pragma pack(pop)

    static_assert(sizeof(GivePacket) == 68, "the give packet's layout (FNG1, protocol 1)");

    constexpr double OfferEvery     = 0.5;    // an offer sent again until answered
    constexpr double OfferRunsOut   = 8.0;    // no answer: not given (an older FNVVR drops FNG1 unread)
    constexpr double RemoveWaitMost = 60.0;   // accepted, our menu open that long: called off
    constexpr double CommitEvery    = 0.7;
    constexpr double CommitRunsOut  = 120.0;  // removed here, never added there: rolled back
    constexpr double PeerGoneMost   = 20.0;
    constexpr double HandoffLife    = 1.0;
    constexpr double InKept         = 600.0;  // answered ids kept: a late copy gets the same answer
    constexpr float  HandReach      = 0.13f;  // past his hand's 12 cm round: 25 cm hand to hand

    // Not given: the Pip-Boy 3000 and its glove (as the trade's)
    constexpr uint32_t PipBoyId = 0x00015038;
    constexpr uint32_t GloveId  = 0x00025B83;

    double nowSeconds() {
      return double(GetTickCount64()) / 1000.0;
    }

    template<typename T>
    T readAt(uintptr_t base, uintptr_t offset) {
      T value;
      std::memcpy(&value, reinterpret_cast<const void*>(base + offset), sizeof(T));
      return value;
    }

    using FormByIdFn    = uint8_t* (__cdecl*)(uint32_t id);
    using RefActivateFn = bool (__fastcall*)(uint8_t* ref, void* unused, uint8_t* actor, bool flag, void* object, int32_t count);

    uintptr_t formById(uint32_t id) {
      return id ? reinterpret_cast<uintptr_t>(reinterpret_cast<FormByIdFn>(VrGame::FormById)(id)) : 0;
    }

    uint32_t idOf(uintptr_t form) {
      return form && VrGameMemory::readable(form, VrGame::FormId + sizeof(uint32_t)) ? readAt<uint32_t>(form, VrGame::FormId) : 0;
    }

    uint8_t typeOf(uintptr_t form) {
      return form && VrGameMemory::readable(form, VrGame::FormType + 1) ? readAt<uint8_t>(form, VrGame::FormType) : 0;
    }

    bool inventoryType(uintptr_t form) {
      uint8_t type = typeOf(form);

      for (uint8_t item : VrGame::InventoryFormTypes) {
        if (type == item)
          return true;
      }

      return false;
    }

    std::string hexId(uint32_t id) {
      return str::format(std::hex, id);
    }

    // ---- what the other threads hand over ----

    struct Heard {
      uint64_t   peer;
      GivePacket packet;
    };

    struct Request {
      uint32_t    coop;
      uint32_t    form;
      int32_t     count;
      std::string from;
    };

    struct Pulse {
      int   hand;
      float amplitude;
      float seconds;
    };

    std::mutex          g_lock;
    std::deque<Heard>   g_heard;
    std::deque<Request> g_requests;
    std::deque<Pulse>   g_pulses;

    // The panel's line
    uint32_t    g_statusSerial = 0;
    std::string g_statusPt, g_statusEn;
    int         g_statusKind = 0;
    bool        g_busy = false;

    // Our inventory for the panel
    bool                    g_wantInventory = false;
    bool                    g_inventoryDirty = true;
    uint32_t                g_inventorySerial = 0;
    std::vector<VrGiveItem> g_inventory;

    // The hand's let go (the game's main thread, as the main loop)
    struct Handoff {
      bool      on = false;
      uint32_t  hand = 0;
      uintptr_t ref = 0;
      uint32_t  refId = 0;
      uint64_t  peer = 0;
      double    at = 0.0;
    } g_handoff;

    void setStatus(int kind, const std::string& portuguese, const std::string& english) {
      std::lock_guard<std::mutex> lock(g_lock);
      g_statusSerial++;
      g_statusKind = kind;
      g_statusPt = portuguese;
      g_statusEn = english;
    }

    void pulse(int hand, float amplitude, float seconds) {
      std::lock_guard<std::mutex> lock(g_lock);

      if (g_pulses.size() < 8)
        g_pulses.push_back({ hand, amplitude, seconds });
    }

    // ---- the scripts (compiled on the main loop, once; trusted by the co-op through vrNvseCompile) ----

    enum Say : uint32_t {
      SayGiven = 0,     // Entregue ao seu amigo
      SayGot,           // Voce recebeu
      SayQuest,         // item de missao
      SayNoAnswer,      // sem resposta
      SayUnknown,       // o jogo dele nao tem
      SayRolledBack,    // voltou para voce
      SayKept,          // ficou com voce
      SayCount
    };

    const char* const SayTexts[SayCount] = {
      "Entregue ao seu amigo: %.0f %z",
      "Voce recebeu do seu amigo: %.0f %z",
      "%z e item de missao: nao pode ser dado",
      "O seu amigo nao respondeu: %z ficou com voce (ele precisa do mesmo FNVVR, d3d9.dll)",
      "O jogo do seu amigo nao tem %z (mods diferentes): ficou com voce",
      "A entrega de %z falhou: o item voltou para voce",
      "Nao deu para entregar %z: ficou com voce",
    };

    struct Scripts {
      bool  tried = false;
      void* count = nullptr;      // player.GetItemCount rI
      void* remove = nullptr;     // player.RemoveItem rI n 1
      void* add = nullptr;        // player.AddItem rI n 1
      void* flags = nullptr;      // 1 quest item, 4 equipped
      void* playable = nullptr;
      void* name = nullptr;
      void* plugin = nullptr;     // GetNthModName (GetSourceModIndex rI)
      void* items = nullptr;      // GetNumItems
      void* object = nullptr;     // GetInventoryObject i
      void* itemCount = nullptr;  // the i-th's count
      void* say[SayCount] = { };
      std::unordered_map<std::string, void*> modIndex;   // GetModIndex "<plugin>", by plugin
    } g_s;

    bool scripts() {
      if (g_s.tried)
        return g_s.count && g_s.remove && g_s.add;

      g_s.tried = true;
      g_s.count  = vrNvseCompile("ref rI\nint n\nBegin Function { rI }\nset n to player.GetItemCount rI\nSetFunctionValue n\nEnd\n");
      g_s.remove = vrNvseCompile("ref rI\nfloat fN\nfloat fB\nfloat fC\nfloat fD\nint n\nBegin Function { rI, fN, fB, fC, fD }\n"
        "set n to fN\nplayer.RemoveItem rI n 1\nSetFunctionValue n\nEnd\n");
      g_s.add    = vrNvseCompile("ref rI\nfloat fN\nfloat fB\nfloat fC\nfloat fD\nint n\nBegin Function { rI, fN, fB, fC, fD }\n"
        "set n to fN\nplayer.AddItem rI n 1\nSetFunctionValue n\nEnd\n");
      g_s.flags  = vrNvseCompile("ref rI\nint iRet\nBegin Function { rI }\nif IsQuestItem rI\nset iRet to 1\nendif\n"
        "if player.GetEquipped rI\nset iRet to iRet + 4\nendif\nSetFunctionValue iRet\nEnd\n");

      if (!g_s.flags)
        g_s.flags = vrNvseCompile("ref rI\nint iRet\nBegin Function { rI }\nif IsQuestItem rI\nset iRet to 1\nendif\nSetFunctionValue iRet\nEnd\n");

      g_s.playable = vrNvseCompile("ref rI\nint p\nBegin Function { rI }\nset p to IsPlayable rI\nSetFunctionValue p\nEnd\n");
      g_s.name     = vrNvseCompile("ref rI\nstring_var s\nBegin Function { rI }\nlet s := $rI\nSetFunctionValue s\nEnd\n");
      g_s.plugin   = vrNvseCompile("ref rI\nint iM\nstring_var s\nBegin Function { rI }\nset iM to GetSourceModIndex rI\n"
        "let s := GetNthModName iM\nSetFunctionValue s\nEnd\n");
      g_s.items    = vrNvseCompile("ref rT\nint n\nBegin Function { rT }\nset n to rT.GetNumItems\nSetFunctionValue n\nEnd\n");
      g_s.object   = vrNvseCompile("ref rT\nfloat fI\nfloat fB\nfloat fC\nfloat fD\nint i\nref rI\n"
        "Begin Function { rT, fI, fB, fC, fD }\nset i to fI\nset rI to rT.GetInventoryObject i\nSetFunctionValue rI\nEnd\n");
      g_s.itemCount = vrNvseCompile("ref rT\nfloat fI\nfloat fB\nfloat fC\nfloat fD\nint i\nint n\nref rI\n"
        "Begin Function { rT, fI, fB, fC, fD }\nset i to fI\nset rI to rT.GetInventoryObject i\nif rI\n"
        "set n to rT.GetItemCount rI\nendif\nSetFunctionValue n\nEnd\n");

      for (uint32_t i = 0; i < SayCount; i++) {
        g_s.say[i] = vrNvseCompile((std::string("ref rI\nfloat fN\nfloat fB\nfloat fC\nstring_var s\nBegin Function { rI, fN, fB, fC }\n"
          "let s := $rI\nMessageEx \"") + SayTexts[i] + "\" " + (std::strstr(SayTexts[i], "%.0f") ? "fN s" : "s") + "\nsv_Destruct s\nEnd\n").c_str());
      }

      std::string failed;
      const std::pair<const char*, void*> named[] = {
        { "count", g_s.count }, { "remove", g_s.remove }, { "add", g_s.add }, { "flags", g_s.flags }, { "playable", g_s.playable },
        { "name", g_s.name }, { "plugin", g_s.plugin }, { "items", g_s.items }, { "object", g_s.object }, { "itemCount", g_s.itemCount },
      };

      for (const auto& one : named) {
        if (!one.second)
          failed += std::string(" ") + one.first;
      }

      for (uint32_t i = 0; i < SayCount; i++) {
        if (!g_s.say[i])
          failed += str::format(" say", i);
      }

      Logger::info(failed.empty() ? str::format("VR: Net: give: ready (protocol ", uint32_t(VrGiveProtocol),
                                      "; hand to hand within 25 cm, or the room panel's DAR ITEM)")
                                  : str::format("VR: Net: give: scripts that did not compile:", failed,
                                      (g_s.count && g_s.remove && g_s.add) ? " (giving still works)" : " (giving is OFF)"));
      return g_s.count && g_s.remove && g_s.add;
    }

    int32_t countOf(uintptr_t form) {
      double value = -1.0;

      if (!g_s.count || !form || !vrNvseNumber(g_s.count, reinterpret_cast<void*>(form), value))
        return -1;

      return int32_t(value + 0.5);
    }

    void say(Say which, uintptr_t form, int32_t count) {
      if (which < SayCount && g_s.say[which] && form)
        vrNvseRunRefNumbers(g_s.say[which], reinterpret_cast<void*>(form), float(count), 0.0f, 0.0f);
    }

    std::string nameOf(uintptr_t form) {
      std::string name;

      if (g_s.name && form)
        vrNvseString(g_s.name, reinterpret_cast<void*>(form), name);

      return name.empty() ? hexId(idOf(form)) : name;
    }

    std::string upperAscii(std::string value) {
      for (char& c : value) {
        if (c >= 'a' && c <= 'z')
          c = char(c - 'a' + 'A');
      }

      return value;
    }

    std::string pluginOf(uintptr_t form) {
      std::string name;

      if (g_s.plugin && form)
        vrNvseString(g_s.plugin, reinterpret_cast<void*>(form), name);

      return name;
    }

    bool questItem(uintptr_t form, bool* equipped = nullptr) {
      double value = 0.0;

      if (!g_s.flags || !vrNvseNumber(g_s.flags, reinterpret_cast<void*>(form), value))
        return false;

      int flags = int(value + 0.5);

      if (equipped)
        *equipped = (flags & 4) != 0;

      return (flags & 1) != 0;
    }

    bool unplayable(uintptr_t form) {
      uint8_t type = typeOf(form);

      if (!g_s.playable || (type != VrGame::FormTypeArmor && type != VrGame::FormTypeWeapon))
        return false;

      double value = 1.0;
      return vrNvseNumber(g_s.playable, reinterpret_cast<void*>(form), value) && value == 0.0;
    }

    // A plugin's index in our load order by its file name; -1 not loaded here, -2 not looked up (no script)
    int32_t modIndexOf(const std::string& plugin, uintptr_t player) {
      if (plugin.empty() || plugin.size() > 47)
        return -2;

      for (char c : plugin) {
        if (c == '"' || c == '\\' || uint8_t(c) < 0x20)
          return -2;
      }

      auto found = g_s.modIndex.find(plugin);
      void* script = nullptr;

      if (found == g_s.modIndex.end()) {
        if (g_s.modIndex.size() >= 64)
          return -2;

        script = vrNvseCompile((std::string("ref rWho\nint iM\nBegin Function { rWho }\nset iM to GetModIndex \"") + plugin
          + "\"\nSetFunctionValue iM\nEnd\n").c_str());
        g_s.modIndex[plugin] = script;
      } else {
        script = found->second;
      }

      double value = -1.0;

      if (!script || !vrNvseNumber(script, reinterpret_cast<void*>(player), value))
        return -2;

      int32_t index = int32_t(value + 0.5);
      return index >= 0 && index < 255 ? index : -1;
    }

    // The giver's form in our game: by its plugin's name (the load orders may differ), else the same id
    uintptr_t resolve(const GivePacket& packet, uintptr_t player, std::string& how) {
      char plugin[sizeof(packet.plugin) + 1] = { };
      std::memcpy(plugin, packet.plugin, sizeof(packet.plugin));
      int32_t index = modIndexOf(plugin, player);
      uint32_t id = packet.form;

      if (index >= 0) {
        id = (uint32_t(index) << 24) | (packet.form & 0x00FFFFFFu);
        how = str::format(plugin, " (index ", index, " here, ", packet.form >> 24, " there)");
      } else if (index == -1) {
        how = str::format(plugin, " is not loaded here");
        return 0;
      } else {
        how = "by its id (the plugin's name not looked up)";
      }

      uintptr_t form = formById(id);
      return form && inventoryType(form) ? form : 0;
    }

    void send(uint64_t peer, uint8_t step, uint32_t id, uint32_t form, int32_t count, uint8_t how, uint8_t reason, const std::string& plugin) {
      GivePacket packet = { };
      packet.magic    = VrGiveMagic;
      packet.protocol = VrGiveProtocol;
      packet.step     = step;
      packet.how      = how;
      packet.reason   = reason;
      packet.id       = id;
      packet.form     = form;
      packet.count    = count;
      std::memcpy(packet.plugin, plugin.c_str(), std::min(plugin.size(), sizeof(packet.plugin) - 1));
      vrNetGiveSendTo(peer, &packet, sizeof(packet));
    }

    const char* stepName(uint8_t step) {
      switch (step) {
        case StepOffer:  return "offer";
        case StepAccept: return "accept";
        case StepRefuse: return "refuse";
        case StepCommit: return "commit";
        case StepAdded:  return "added";
        case StepCancel: return "cancel";
        default:         return "?";
      }
    }

    std::string whoOf(uint64_t peer) {
      int32_t coop = vrNetGiveCoopOfPeer(peer);

      if (coop >= 0) {
        VrNvcoopPlayer players[8] = { };
        uint32_t n = vrNvcoopPlayers(players, 8);

        for (uint32_t i = 0; i < n && i < 8; i++) {
          if (int32_t(players[i].id) == coop && players[i].name[0])
            return str::format(players[i].name, " (co-op ", coop, ")");
        }

        return str::format("co-op player ", coop);
      }

      return str::format("peer ", std::hex, peer);
    }

    // ---- the giver's side ----

    struct Out {
      uint32_t    id = 0;
      uint64_t    peer = 0;
      uintptr_t   form = 0;
      uint32_t    formId = 0;
      int32_t     count = 0;
      uint8_t     how = HowMenu;
      int         hand = 1;
      int         stage = 0;         // 0 offered, 1 accepted (to remove), 2 removed and committed, 3 to roll back
      double      began = 0.0, stageAt = 0.0, nextSend = 0.0, goneSince = 0.0;
      int32_t     removed = 0;
      std::string plugin, name, who;
    };

    std::vector<Out> g_out;

    // ---- the receiver's side ----

    struct In {
      uint32_t  id = 0;
      uint64_t  peer = 0;
      uintptr_t form = 0;
      int32_t   count = 0;
      bool      commit = false;    // the commit came, not added yet (a menu open, a load)
      bool      added = false;
      int32_t   got = 0;
      double    at = 0.0;
      uint8_t   how = HowMenu;
      bool      waitSaid = false;
    };

    std::vector<In> g_in;

    In* findIn(uint64_t peer, uint32_t id) {
      for (In& in : g_in) {
        if (in.peer == peer && in.id == id)
          return &in;
      }

      return nullptr;
    }

    Out* findOut(uint64_t peer, uint32_t id) {
      for (Out& out : g_out) {
        if (out.peer == peer && out.id == id)
          return &out;
      }

      return nullptr;
    }

    void finish(Out& out, int kind, const std::string& pt, const std::string& en) {
      setStatus(kind, pt, en);
      std::lock_guard<std::mutex> lock(g_lock);
      g_inventoryDirty = true;
      (void) out;
    }

    bool startOut(uintptr_t player, uint64_t peer, uintptr_t form, int32_t count, uint8_t how, int hand, const std::string& from) {
      uint32_t formId = idOf(form);
      std::string name = nameOf(form);
      std::string who = whoOf(peer);

      if (!formId || (formId >> 24) == 0xFF) {
        Logger::warn(str::format("VR: Net: give: failed: ", name, " (", hexId(formId), ") is made by the game (no plugin): it cannot be given"));
        say(SayKept, form, count);
        setStatus(2, str::format(upperAscii(name), " NAO PODE SER DADO"), str::format(upperAscii(name), " CANNOT BE GIVEN"));
        return false;
      }

      if (formId == PipBoyId || formId == GloveId || unplayable(form)) {
        Logger::warn(str::format("VR: Net: give: failed: ", name, " (", hexId(formId), ") is the Pip-Boy or not playable: not given"));
        say(SayKept, form, count);
        setStatus(2, str::format(upperAscii(name), " NAO PODE SER DADO"), str::format(upperAscii(name), " CANNOT BE GIVEN"));
        return false;
      }

      if (questItem(form)) {
        Logger::info(str::format("VR: Net: give: refused here: ", name, " (", hexId(formId), ") is a quest item"));
        say(SayQuest, form, count);
        setStatus(2, "ITEM DE MISSAO: NAO PODE SER DADO", "QUEST ITEM: CANNOT BE GIVEN");
        return false;
      }

      int32_t have = countOf(form);

      if (have < 1) {
        Logger::warn(str::format("VR: Net: give: failed: we carry no ", name, " (", hexId(formId), ", count ", have, ")"));
        setStatus(2, "VOCE NAO TEM MAIS ESSE ITEM", "YOU NO LONGER HAVE THAT ITEM");
        return false;
      }

      // A new id each time, also after a restart (his game keeps answered ids 10 min)
      static uint32_t serial = 0;
      LARGE_INTEGER counter = { };
      QueryPerformanceCounter(&counter);
      Out out;
      out.id      = (uint32_t(counter.QuadPart) * 2654435761u) ^ (uint32_t(GetTickCount()) << 8) ^ (++serial);

      if (!out.id)
        out.id = 1;
      out.peer    = peer;
      out.form    = form;
      out.formId  = formId;
      out.count   = std::clamp(count, 1, have);
      out.how     = how;
      out.hand    = hand;
      out.began   = out.stageAt = nowSeconds();
      out.nextSend = out.began;
      out.plugin  = pluginOf(form);
      out.name    = name;
      out.who     = who;
      g_out.push_back(out);
      Logger::info(str::format("VR: Net: give: sent an offer (", hexId(out.id), "): ", out.count, " of ", name, " (", hexId(formId), ", ",
        out.plugin.empty() ? std::string("plugin not known") : out.plugin, ", we carry ", have, ") to ", who, ", by ",
        how == HowHand ? str::format("the ", hand ? "right" : "left", " hand") : from, "; nothing leaves us until his game accepts"));
      setStatus(0, str::format("OFERECENDO ", out.count, " ", upperAscii(name), "..."), str::format("OFFERING ", out.count, " ", upperAscii(name), "..."));
      return true;
    }

    void stepOut(Out& out, uintptr_t player, bool loading, double now) {
      bool known = vrNetGivePeerKnown(out.peer);

      if (known)
        out.goneSince = 0.0;
      else if (out.goneSince == 0.0)
        out.goneSince = now;

      switch (out.stage) {
        case 0: {
          if (now - out.stageAt > OfferRunsOut || (out.goneSince != 0.0 && now - out.goneSince > 3.0)) {
            Logger::warn(str::format("VR: Net: give: failed (", hexId(out.id), "): ", out.who, " never answered the offer of ", out.name,
              " in ", int(now - out.stageAt), " s (his FNVVR older than the give protocol ", uint32_t(VrGiveProtocol), ", or gone): nothing removed"));
            send(out.peer, StepCancel, out.id, out.formId, out.count, out.how, ReasonNone, out.plugin);
            say(SayNoAnswer, out.form, out.count);
            finish(out, 2, "SEM RESPOSTA: ELE PRECISA DO MESMO FNVVR (D3D9.DLL)", "NO ANSWER: HE NEEDS THE SAME FNVVR (D3D9.DLL)");
            out.stage = -1;
            return;
          }

          if (now >= out.nextSend) {
            send(out.peer, StepOffer, out.id, out.formId, out.count, out.how, ReasonNone, out.plugin);
            out.nextSend = now + OfferEvery;
          }

          return;
        }

        case 1: {
          // His game accepted: removed here now (not while a menu is open: the inventory gate)
          if (loading || !player || vrInventoryDefer("give: RemoveItem")) {
            if (now - out.stageAt > RemoveWaitMost) {
              Logger::warn(str::format("VR: Net: give: failed (", hexId(out.id), "): a menu or a load kept ", out.name,
                " from being removed for ", int(RemoveWaitMost), " s: called off, nothing removed"));
              send(out.peer, StepCancel, out.id, out.formId, out.count, out.how, ReasonNone, out.plugin);
              say(SayKept, out.form, out.count);
              finish(out, 2, "CANCELADO: ITEM FICOU COM VOCE", "CALLED OFF: THE ITEM STAYS WITH YOU");
              out.stage = -1;
            }

            return;
          }

          int32_t before = countOf(out.form);

          if (before < 1) {
            Logger::warn(str::format("VR: Net: give: failed (", hexId(out.id), "): no ", out.name, " left to remove (count ", before, "): called off"));
            send(out.peer, StepCancel, out.id, out.formId, out.count, out.how, ReasonNone, out.plugin);
            finish(out, 2, "VOCE NAO TEM MAIS ESSE ITEM", "YOU NO LONGER HAVE THAT ITEM");
            out.stage = -1;
            return;
          }

          int32_t asked = std::min(out.count, before);
          double ignored = 0.0;
          vrNvseNumberRefNumbers(g_s.remove, reinterpret_cast<void*>(out.form), float(asked), 0.0f, 0.0f, 0.0f, ignored);
          vrInventoryRan("give: RemoveItem");
          int32_t after = countOf(out.form);
          out.removed = after >= 0 ? before - after : asked;

          if (out.removed <= 0) {
            Logger::warn(str::format("VR: Net: give: failed (", hexId(out.id), "): RemoveItem took none of ", out.name, " (", before, " -> ", after,
              "): called off"));
            send(out.peer, StepCancel, out.id, out.formId, out.count, out.how, ReasonNone, out.plugin);
            say(SayKept, out.form, out.count);
            finish(out, 2, "NAO DEU PARA TIRAR O ITEM: CANCELADO", "COULD NOT REMOVE THE ITEM: CALLED OFF");
            out.stage = -1;
            return;
          }

          out.stage   = 2;
          out.stageAt = now;
          out.nextSend = now;
          Logger::info(str::format("VR: Net: give: removed (", hexId(out.id), "): ", out.removed, " of ", out.name, " (", before, " -> ", after,
            "); commit sent to ", out.who));
          // The commit at once (stage 2)
          stepOut(out, player, loading, now);
          return;
        }

        case 2: {
          if ((out.goneSince != 0.0 && now - out.goneSince > PeerGoneMost) || now - out.stageAt > CommitRunsOut) {
            Logger::warn(str::format("VR: Net: give: failed (", hexId(out.id), "): ", out.who, out.goneSince != 0.0 ? " left" : " never said it was added",
              " (", int(now - out.stageAt), " s): rolling back ", out.removed, " of ", out.name));
            send(out.peer, StepCancel, out.id, out.formId, out.removed, out.how, ReasonNone, out.plugin);
            out.stage = 3;
            out.stageAt = now;
            return;
          }

          if (now >= out.nextSend) {
            send(out.peer, StepCommit, out.id, out.formId, out.removed, out.how, ReasonNone, out.plugin);
            out.nextSend = now + CommitEvery;
          }

          return;
        }

        case 3: {
          // Rolled back: ours again (after any menu)
          if (loading || !player || vrInventoryDefer("give: AddItem (rolled back)"))
            return;

          double ignored = 0.0;
          int32_t before = countOf(out.form);
          vrNvseNumberRefNumbers(g_s.add, reinterpret_cast<void*>(out.form), float(out.removed), 0.0f, 0.0f, 0.0f, ignored);
          vrInventoryRan("give: AddItem (rolled back)");
          int32_t after = countOf(out.form);
          Logger::warn(str::format("VR: Net: give: rolled back (", hexId(out.id), "): ", out.removed, " of ", out.name, " ours again (", before,
            " -> ", after, ")"));
          say(SayRolledBack, out.form, out.removed);
          finish(out, 2, "FALHOU: O ITEM VOLTOU PARA VOCE", "FAILED: THE ITEM CAME BACK TO YOU");
          out.stage = -1;
          return;
        }

        default:
          return;
      }
    }

    // ---- the packets ----

    void heardOnMainLoop(uint64_t peer, const GivePacket& packet, uintptr_t player, bool loading) {
      double now = nowSeconds();
      const char* step = stepName(packet.step);

      if (packet.protocol != VrGiveProtocol) {
        Logger::warn(str::format("VR: Net: give: a ", step, " of give protocol ", uint32_t(packet.protocol), " from ", whoOf(peer), " (ours ",
          uint32_t(VrGiveProtocol), "): both need the same FNVVR (d3d9.dll)"));

        if (packet.step == StepOffer || packet.step == StepCommit)
          send(peer, StepRefuse, packet.id, packet.form, packet.count, packet.how, ReasonProtocol, std::string());

        return;
      }

      switch (packet.step) {
        case StepOffer: {
          if (In* in = findIn(peer, packet.id)) {
            send(peer, in->added ? StepAdded : StepAccept, packet.id, packet.form, in->added ? in->got : packet.count, packet.how, ReasonNone, std::string());
            return;
          }

          std::string how;
          uintptr_t form = (!loading && player) ? resolve(packet, player, how) : 0;

          if (!form) {
            uint8_t reason = (loading || !player) ? ReasonNotReady : ReasonUnknown;
            Logger::warn(str::format("VR: Net: give: refused an offer (", hexId(packet.id), ") from ", whoOf(peer), ": ", packet.count, " of ",
              hexId(packet.form), " ", reason == ReasonNotReady ? "(we are loading)" : str::format("not an item in our game (", how, ")")));
            send(peer, StepRefuse, packet.id, packet.form, packet.count, packet.how, reason, std::string());
            return;
          }

          In in;
          in.id    = packet.id;
          in.peer  = peer;
          in.form  = form;
          in.count = packet.count;
          in.at    = now;
          in.how   = packet.how;
          g_in.push_back(in);
          send(peer, StepAccept, packet.id, packet.form, packet.count, packet.how, ReasonNone, std::string());
          Logger::info(str::format("VR: Net: give: acked an offer (", hexId(packet.id), ") from ", whoOf(peer), ": ", packet.count, " of ",
            nameOf(form), " (", hexId(idOf(form)), ", ", how, ", by ", packet.how == HowHand ? "his hand" : "his panel", ")"));
          return;
        }

        case StepCommit: {
          In* in = findIn(peer, packet.id);

          if (in && in->added) {
            send(peer, StepAdded, packet.id, packet.form, in->got, packet.how, ReasonNone, std::string());
            return;
          }

          if (!in) {
            // Our accept seen, his offer's record lost here (a load between): the commit says it all
            std::string how;
            uintptr_t form = (!loading && player) ? resolve(packet, player, how) : 0;

            if (!form) {
              if (!loading && player) {
                Logger::warn(str::format("VR: Net: give: a commit (", hexId(packet.id), ") from ", whoOf(peer), " for ", hexId(packet.form),
                  " not known here (", how, "): refused (he rolls back)"));
                send(peer, StepRefuse, packet.id, packet.form, packet.count, packet.how, ReasonUnknown, std::string());
              }

              return;
            }

            In made;
            made.id    = packet.id;
            made.peer  = peer;
            made.form  = form;
            made.at    = now;
            made.how   = packet.how;
            g_in.push_back(made);
            in = &g_in.back();
            Logger::info(str::format("VR: Net: give: a commit (", hexId(packet.id), ") with no offer kept here: taken (", how, ")"));
          }

          if (!in->commit)
            Logger::info(str::format("VR: Net: give: commit heard (", hexId(packet.id), "): ", packet.count, " of ", nameOf(in->form), " to add"));

          in->commit = true;
          in->count  = packet.count;
          return;
        }

        case StepCancel: {
          if (In* in = findIn(peer, packet.id)) {
            if (in->added) {
              Logger::warn(str::format("VR: Net: give: a cancel (", hexId(packet.id), ") from ", whoOf(peer), " after ", in->got, " of ",
                nameOf(in->form), " was added here: kept (his side rolled back: one each)"));
            } else {
              Logger::info(str::format("VR: Net: give: cancelled (", hexId(packet.id), ") by ", whoOf(peer), " before it was added: nothing added"));
              in->count = 0;
              in->commit = false;
              in->added = true;   // answered: a late commit gets "added 0"
              in->got = 0;
            }
          }

          return;
        }

        case StepAccept: {
          Out* out = findOut(peer, packet.id);

          if (out && out->stage == 0) {
            out->stage = 1;
            out->stageAt = now;
            Logger::info(str::format("VR: Net: give: acked by ", out->who, " (", hexId(out->id), ") in ", int((now - out->began) * 1000.0), " ms: ",
              out->name, " known in his game; removing it here"));
          }

          return;
        }

        case StepRefuse: {
          Out* out = findOut(peer, packet.id);

          if (!out || out->stage < 0)
            return;

          const char* why = packet.reason == ReasonUnknown ? "the item is not in his game (other mods)"
                          : packet.reason == ReasonNotReady ? "his game is loading"
                          : packet.reason == ReasonProtocol ? "his FNVVR's give protocol differs"
                          : "his game could not add it";

          if (out->stage == 2) {
            Logger::warn(str::format("VR: Net: give: refused at the commit by ", out->who, " (", hexId(out->id), "): ", why, ": rolling back"));
            out->stage = 3;
            out->stageAt = now;
            return;
          }

          Logger::warn(str::format("VR: Net: give: failed (", hexId(out->id), "): refused by ", out->who, ": ", why, "; nothing removed"));

          if (packet.reason == ReasonUnknown) {
            say(SayUnknown, out->form, out->count);
            finish(*out, 2, "O JOGO DELE NAO TEM ESSE ITEM (MODS DIFERENTES)", "HIS GAME LACKS THAT ITEM (OTHER MODS)");
          } else if (packet.reason == ReasonProtocol) {
            say(SayNoAnswer, out->form, out->count);
            finish(*out, 2, "ELE PRECISA DO MESMO FNVVR (D3D9.DLL)", "HE NEEDS THE SAME FNVVR (D3D9.DLL)");
          } else {
            say(SayKept, out->form, out->count);
            finish(*out, 2, "ELE NAO PODE RECEBER AGORA: TENTE DE NOVO", "HE CANNOT TAKE IT NOW: TRY AGAIN");
          }

          out->stage = -1;
          return;
        }

        case StepAdded: {
          Out* out = findOut(peer, packet.id);

          if (!out || out->stage != 2)
            return;

          Logger::info(str::format("VR: Net: give: done (", hexId(out->id), "): ", out->who, " added ", packet.count, " of ", out->name,
            " (we removed ", out->removed, ") in ", int((now - out->began) * 1000.0), " ms"));
          say(SayGiven, out->form, out->removed);
          pulse(out->how == HowHand ? out->hand : 1, 0.6f, 0.12f);
          finish(*out, 1, str::format("ENTREGUE: ", out->removed, " ", upperAscii(out->name)),
            str::format("GIVEN: ", out->removed, " ", upperAscii(out->name)));
          out->stage = -1;
          return;
        }

        default:
          return;
      }
    }

    void stepIn(In& in, uintptr_t player, bool loading) {
      if (!in.commit || in.added)
        return;

      if (loading || !player || vrInventoryDefer("give: AddItem (from the other player)")) {
        if (!in.waitSaid) {
          in.waitSaid = true;
          Logger::info(str::format("VR: Net: give: (", hexId(in.id), ") waits for our menu or load to end before it is added"));
        }

        return;
      }

      int32_t before = countOf(in.form);
      double ignored = 0.0;
      vrNvseNumberRefNumbers(g_s.add, reinterpret_cast<void*>(in.form), float(in.count), 0.0f, 0.0f, 0.0f, ignored);
      vrInventoryRan("give: AddItem (from the other player)");
      int32_t after = countOf(in.form);
      int32_t got = (before >= 0 && after >= 0) ? after - before : in.count;

      if (got <= 0) {
        Logger::warn(str::format("VR: Net: give: failed (", hexId(in.id), "): AddItem gave none of ", nameOf(in.form), " (", before, " -> ", after,
          "): refused, he rolls back"));
        send(in.peer, StepRefuse, in.id, idOf(in.form), in.count, in.how, ReasonNotAdded, std::string());
        in.commit = false;
        in.added = true;
        in.got = 0;
        return;
      }

      in.added = true;
      in.commit = false;
      in.got = got;
      send(in.peer, StepAdded, in.id, idOf(in.form), got, in.how, ReasonNone, std::string());
      std::string name = nameOf(in.form);
      Logger::info(str::format("VR: Net: give: added (", hexId(in.id), "): ", got, " of ", name, " (", hexId(idOf(in.form)), ", ", before, " -> ",
        after, ") from ", whoOf(in.peer), "; told him"));
      say(SayGot, in.form, got);
      pulse(2, 0.5f, 0.15f);
      setStatus(1, str::format("RECEBIDO: ", got, " ", upperAscii(name)), str::format("RECEIVED: ", got, " ", upperAscii(name)));
      std::lock_guard<std::mutex> lock(g_lock);
      g_inventoryDirty = true;
    }

    // ---- the hand's handoff: picked up here, then offered ----

    void stepHandoff(uintptr_t player, bool loading, double now) {
      if (!g_handoff.on)
        return;

      Handoff h = g_handoff;
      g_handoff.on = false;

      if (now - h.at > HandoffLife || loading || !player)
        return;

      auto ref = reinterpret_cast<uint8_t*>(h.ref);

      if (formById(h.refId) != h.ref || !VrGameMemory::readable(h.ref, VrGame::RefBaseForm + sizeof(uintptr_t))) {
        Logger::warn(str::format("VR: Net: give: the item let go of at the other player (", hexId(h.refId), ") is gone already: not given"));
        return;
      }

      uintptr_t base = readAt<uintptr_t>(h.ref, VrGame::RefBaseForm);

      if (!inventoryType(base))
        return;

      if (vrInventoryDefer("give: picking up the item handed over")) {
        Logger::info("VR: Net: give: a menu is open: the item handed over just falls");
        return;
      }

      std::string name = nameOf(base);

      if (questItem(base)) {
        Logger::info(str::format("VR: Net: give: refused here: ", name, " (", hexId(idOf(base)), ") handed over is a quest item: it falls"));
        say(SayQuest, base, 1);
        return;
      }

      int32_t before = countOf(base);
      bool taken = reinterpret_cast<RefActivateFn>(VrGame::RefActivate)(ref, nullptr, reinterpret_cast<uint8_t*>(player), false, nullptr, 1);
      int32_t after = countOf(base);
      int32_t got = (before >= 0 && after >= 0) ? after - before : 0;
      Logger::info(str::format("VR: Net: give: our ", h.hand ? "right" : "left", " hand let go of ", name, " (", hexId(h.refId), ") at ",
        whoOf(h.peer), ": picked up here (", taken ? "taken" : "refused", ", ", before, " -> ", after, ")"));

      if (got <= 0)
        return;

      startOut(player, h.peer, base, got, HowHand, int(h.hand), "the hand");
    }

    // ---- our inventory for the panel ----

    struct Reading {
      bool      on = false;
      int32_t   total = 0;
      int32_t   next = 0;
      double    at = -100.0;
      std::vector<VrGiveItem> items;
    } g_read;

    void stepInventory(uintptr_t player, bool loading, double now) {
      bool want, dirty;

      {
        std::lock_guard<std::mutex> lock(g_lock);
        want = g_wantInventory;
        dirty = g_inventoryDirty;
      }

      if (!want || loading || !player || !g_s.items || !g_s.object || !g_s.itemCount) {
        g_read.on = false;
        return;
      }

      if (!g_read.on) {
        if (!dirty && now - g_read.at < 5.0)
          return;

        double total = 0.0;

        if (!vrNvseNumber(g_s.items, reinterpret_cast<void*>(player), total))
          return;

        g_read = Reading();
        g_read.on = true;
        g_read.total = std::clamp(int32_t(total), 0, 600);

        std::lock_guard<std::mutex> lock(g_lock);
        g_inventoryDirty = false;
      }

      for (int32_t done = 0; done < 32 && g_read.next < g_read.total; done++, g_read.next++) {
        void* object = nullptr;
        double count = 0.0;
        float i = float(g_read.next);

        if (!vrNvseFormRefNumbers(g_s.object, reinterpret_cast<void*>(player), i, 0.0f, 0.0f, 0.0f, object) || !object
         || !vrNvseNumberRefNumbers(g_s.itemCount, reinterpret_cast<void*>(player), i, 0.0f, 0.0f, 0.0f, count) || count < 1.0)
          continue;

        uintptr_t form = reinterpret_cast<uintptr_t>(object);
        uint32_t id = idOf(form);

        if (!id || id == PipBoyId || id == GloveId || (id >> 24) == 0xFF || !inventoryType(form) || unplayable(form))
          continue;

        bool merged = false;

        for (VrGiveItem& item : g_read.items) {
          if (item.form == id) {
            item.count = std::max(item.count, int32_t(count));
            merged = true;
          }
        }

        if (merged)
          continue;

        VrGiveItem item;
        item.form  = id;
        item.count = int32_t(count);
        item.quest = questItem(form, &item.equipped);
        item.name  = nameOf(form);
        g_read.items.push_back(item);
      }

      if (g_read.next < g_read.total)
        return;

      std::sort(g_read.items.begin(), g_read.items.end(), [] (const VrGiveItem& a, const VrGiveItem& b) {
        if (a.quest != b.quest)
          return !a.quest;

        return _stricmp(a.name.c_str(), b.name.c_str()) < 0;
      });

      uint32_t quests = 0;

      for (const VrGiveItem& item : g_read.items)
        quests += item.quest ? 1 : 0;

      {
        std::lock_guard<std::mutex> lock(g_lock);
        g_inventory = g_read.items;
        g_inventorySerial++;
      }

      Logger::info(str::format("VR: Net: give: our inventory read for the panel: ", g_read.items.size(), " kinds (", quests, " quest items, not givable) of ",
        g_read.total, " entries"));
      g_read.on = false;
      g_read.at = now;
    }

  }


  void vrNetGiveHeard(uint64_t peer, const uint8_t* data, uint32_t size) {
    if (!data || size < sizeof(GivePacket))
      return;

    GivePacket packet;
    std::memcpy(&packet, data, sizeof(packet));

    if (packet.magic != VrGiveMagic)
      return;

    std::lock_guard<std::mutex> lock(g_lock);

    if (g_heard.size() < 128)
      g_heard.push_back({ peer, packet });
  }


  void vrNetGiveOnMainLoop(uintptr_t player, bool loading) {
    std::deque<Heard> heard;
    std::deque<Request> requests;
    bool want = false;

    {
      std::lock_guard<std::mutex> lock(g_lock);
      heard.swap(g_heard);
      requests.swap(g_requests);
      want = g_wantInventory;
    }

    if (heard.empty() && requests.empty() && g_out.empty() && g_in.empty() && !g_handoff.on && !want)
      return;

    if (!scripts()) {
      for (const Request& request : requests)
        Logger::warn(str::format("VR: Net: give: failed: asked by ", request.from, " but the give scripts did not compile"));

      if (!requests.empty())
        setStatus(2, "DAR ITEM NAO FUNCIONA NESTE JOGO (VER O LOG)", "GIVING DOES NOT WORK IN THIS GAME (SEE THE LOG)");

      g_handoff.on = false;
      std::lock_guard<std::mutex> lock(g_lock);
      g_busy = false;
      return;
    }

    double now = nowSeconds();

    for (const Heard& one : heard)
      heardOnMainLoop(one.peer, one.packet, player, loading);

    for (const Request& request : requests) {
      uint64_t peer = vrNetGivePeerOfCoop(request.coop);
      uintptr_t form = formById(request.form);

      if (!peer) {
        Logger::warn(str::format("VR: Net: give: failed: co-op player ", request.coop, "'s FNVVR is not heard here (asked by ", request.from, ")"));
        setStatus(2, "O FNVVR DELE NAO ESTA CONECTADO", "HIS FNVVR IS NOT CONNECTED");
        continue;
      }

      if (!form || !inventoryType(form)) {
        Logger::warn(str::format("VR: Net: give: failed: ", hexId(request.form), " is no item here (asked by ", request.from, ")"));
        setStatus(2, "ITEM NAO ENCONTRADO", "ITEM NOT FOUND");
        continue;
      }

      if (loading || !player) {
        setStatus(2, "ESPERE O JOGO CARREGAR", "WAIT FOR THE GAME TO LOAD");
        continue;
      }

      startOut(player, peer, form, request.count, HowMenu, 1, request.from);
    }

    stepHandoff(player, loading, now);

    for (Out& out : g_out)
      stepOut(out, player, loading, now);

    g_out.erase(std::remove_if(g_out.begin(), g_out.end(), [] (const Out& out) { return out.stage < 0; }), g_out.end());

    for (In& in : g_in)
      stepIn(in, player, loading);

    g_in.erase(std::remove_if(g_in.begin(), g_in.end(), [now] (const In& in) {
      return (in.added && now - in.at > InKept) || (!in.added && !in.commit && now - in.at > CommitRunsOut + 60.0);
    }), g_in.end());

    while (g_in.size() > 64)
      g_in.erase(g_in.begin());

    {
      std::lock_guard<std::mutex> lock(g_lock);
      g_busy = !g_out.empty();
    }

    stepInventory(player, loading, now);
  }


  bool vrNetGiveHandoff(uint32_t hand, const void* ref, uint32_t refId) {
    if (hand > 1 || !ref || !refId || g_handoff.on || !vrNetHasPeers())
      return false;

    float distance = 0.0f;
    uint64_t peer = vrNetGivePeerNearHand(hand, HandReach, distance);

    if (!peer)
      return false;

    g_handoff.on    = true;
    g_handoff.hand  = hand;
    g_handoff.ref   = reinterpret_cast<uintptr_t>(ref);
    g_handoff.refId = refId;
    g_handoff.peer  = peer;
    g_handoff.at    = nowSeconds();
    Logger::info(str::format("VR: Net: give: our ", hand ? "right" : "left", " hand let go of ", hexId(refId), " ", int(distance * 100.0f),
      " cm past the other player's hand / body round: handed over (picked up and offered on the main loop)"));
    return true;
  }


  void vrNetGiveWantInventory(bool want) {
    std::lock_guard<std::mutex> lock(g_lock);

    if (want && !g_wantInventory)
      g_inventoryDirty = true;

    g_wantInventory = want;
  }


  uint32_t vrNetGiveInventory(std::vector<VrGiveItem>& out) {
    std::lock_guard<std::mutex> lock(g_lock);
    out = g_inventory;
    return g_inventorySerial;
  }


  bool vrNetGiveStart(uint32_t coopPlayer, uint32_t form, int32_t count, const char* from) {
    std::lock_guard<std::mutex> lock(g_lock);

    if (g_busy || !g_requests.empty())
      return false;

    g_requests.push_back({ coopPlayer, form, std::max(count, 1), from ? from : "?" });
    g_busy = true;
    Logger::info(str::format("VR: Net: give: asked by ", from ? from : "?", ": ", count, " of ", hexId(form), " to co-op player ", coopPlayer));
    return true;
  }


  uint32_t vrNetGiveStatus(std::string& portuguese, std::string& english, int& kind) {
    std::lock_guard<std::mutex> lock(g_lock);
    portuguese = g_statusPt;
    english = g_statusEn;
    kind = g_statusKind;
    return g_statusSerial;
  }


  bool vrNetGiveBusy() {
    std::lock_guard<std::mutex> lock(g_lock);
    return g_busy;
  }


  bool vrNetGiveTakePulse(int& hand, float& amplitude, float& seconds) {
    std::lock_guard<std::mutex> lock(g_lock);

    if (g_pulses.empty())
      return false;

    hand = g_pulses.front().hand;
    amplitude = g_pulses.front().amplitude;
    seconds = g_pulses.front().seconds;
    g_pulses.pop_front();
    return true;
  }

}
