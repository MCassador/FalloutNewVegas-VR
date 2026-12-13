// 11/11 (user: "make it show up without Steam like the mod I gave you [MODWVR], looking for the IP, without removing the co-op's"):
// a list of co-op hosts with no server and no Steam. Who hosts announces himself on the BitTorrent DHT (the public network of
// nodes MODWVR's list uses too) under a key of ours, and answers a "who are you" (his name, the co-op's port) on UDP 27962; who
// looks asks the DHT for that key's addresses, asks each, and also asks the LAN (Radmin VPN's network included) by broadcast.
// The rooms found are listed in the VR menu's Online tab; picking one writes its address in NVCoop.ini's JoinAddress (the
// co-op's own Join Co-op then uses it). Its own thread and socket; every step logged ("VR: Net: Lobby: ...").
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <windows.h>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_nvcoop_bridge.h"
#include "vr_net.h"
#include "vr_game_memory.h"

namespace dxvk {

  namespace {

    using StartupFn  = int (__stdcall*)(uint16_t, void*);
    using SocketFn   = uintptr_t (__stdcall*)(int, int, int);
    using BindFn     = int (__stdcall*)(uintptr_t, const void*, int);
    using SendToFn   = int (__stdcall*)(uintptr_t, const char*, int, int, const void*, int);
    using RecvFromFn = int (__stdcall*)(uintptr_t, char*, int, int, void*, int*);
    using SetOptFn   = int (__stdcall*)(uintptr_t, int, int, const char*, int);
    using CloseFn    = int (__stdcall*)(uintptr_t);
    using HostFn     = void* (__stdcall*)(const char*);
    using ErrorFn    = int (__stdcall*)();
    using WsaIoctlFn = int (__stdcall*)(uintptr_t, DWORD, void*, DWORD, void*, DWORD, DWORD*, void*, void*);

    constexpr uintptr_t NoSocket   = ~uintptr_t(0);
    constexpr uint16_t  LobbyPort  = 27962;
    constexpr char      Ask[]      = "FNL1?";
    constexpr char      Answer[]   = "FNL1!";
    // 11/11 (the review M3: a 5-byte question was answered with up to 70 bytes, to any address, as often as asked: a UDP
    // reflector): the question is sent padded to 32 bytes and only a question at least as long as its answer is answered
    // (the name is at most 24, the answer 31); one answer per address every 2 s
    constexpr size_t    AskSize    = 32;
    constexpr size_t    NameMost   = 24;

    // sha1("FNVVR-coop-lobby-1"): the DHT key every FNVVR host announces under
    constexpr uint8_t LobbyKey[20] = { 0xCC, 0x22, 0x81, 0x92, 0x3F, 0x2B, 0x6E, 0x1C, 0x0F, 0x93, 0x16, 0xBE, 0x54, 0x14, 0xC7, 0xF9, 0x58, 0xC3, 0xB9, 0x28 };

    struct Addr4 {
      uint16_t family;
      uint16_t port;     // network order
      uint32_t ip;       // network order
      uint8_t  zero[8];
    };

    struct Ws {
      SocketFn socket = nullptr; BindFn bind = nullptr; SendToFn sendto = nullptr; RecvFromFn recvfrom = nullptr;
      SetOptFn setopt = nullptr; CloseFn close = nullptr; HostFn host = nullptr; ErrorFn error = nullptr;
      WsaIoctlFn ioctl = nullptr;
    } g_ws;

    uintptr_t g_sock = NoSocket;
    unsigned long (__stdcall* g_inetAddr)(const char*) = nullptr;
    uint32_t g_dhtReplies = 0;
    uint8_t   g_nodeId[20] = { };
    std::atomic<bool>     g_hosting { false };
    std::atomic<uint16_t> g_coopPort { 27960 };
    std::atomic<bool>     g_started { false };
    std::atomic<bool>     g_searchNow { false };
    // 11/11 (the rooms' screen): a look for rooms under way
    std::atomic<bool>     g_searching { false };
    // 11/11 (user: the game did not close properly; the room list kept looking and logging while the game was going down): stop
    std::atomic<bool>     g_quit { false };
    // 11/11 (the review M6: the thread looked for rooms every minute for the whole game once the VR menu was opened):
    // rooms looked for by themselves only for 10 minutes after the user asked (the rooms' screen, Procurar agora)
    std::atomic<DWORD>    g_lookUntil { 0 };
    std::mutex g_roomsLock;
    std::vector<VrNetRoom> g_rooms;
    std::string g_myName;

    uint16_t netOrder(uint16_t v) { return uint16_t((v >> 8) | (v << 8)); }

    std::string ipText(uint32_t ip) {
      const uint8_t* b = reinterpret_cast<const uint8_t*>(&ip);
      return str::format(uint32_t(b[0]), ".", uint32_t(b[1]), ".", uint32_t(b[2]), ".", uint32_t(b[3]));
    }

    bool load() {
      HMODULE dll = LoadLibraryA("ws2_32.dll");

      if (!dll)
        return false;

      auto proc = [dll](const char* name) { return reinterpret_cast<void*>(GetProcAddress(dll, name)); };
      auto startup = reinterpret_cast<StartupFn>(proc("WSAStartup"));
      g_ws.socket   = reinterpret_cast<SocketFn>(proc("socket"));
      g_ws.bind     = reinterpret_cast<BindFn>(proc("bind"));
      g_ws.sendto   = reinterpret_cast<SendToFn>(proc("sendto"));
      g_ws.recvfrom = reinterpret_cast<RecvFromFn>(proc("recvfrom"));
      g_ws.setopt   = reinterpret_cast<SetOptFn>(proc("setsockopt"));
      g_ws.close    = reinterpret_cast<CloseFn>(proc("closesocket"));
      g_ws.host     = reinterpret_cast<HostFn>(proc("gethostbyname"));
      g_inetAddr    = reinterpret_cast<unsigned long (__stdcall*)(const char*)>(proc("inet_addr"));
      g_ws.error    = reinterpret_cast<ErrorFn>(proc("WSAGetLastError"));
      g_ws.ioctl    = reinterpret_cast<WsaIoctlFn>(proc("WSAIoctl"));

      if (!startup || !g_ws.socket || !g_ws.bind || !g_ws.sendto || !g_ws.recvfrom || !g_ws.setopt || !g_ws.close || !g_ws.host || !g_ws.error)
        return false;

      static char data[512];
      return startup(0x0202, data) == 0;
    }

    void sendTo(uint32_t ip, uint16_t port, const std::string& data) {
      Addr4 to = { 2, netOrder(port), ip, { } };
      g_ws.sendto(g_sock, data.data(), int(data.size()), 0, &to, sizeof(to));
    }

    // ------------------------------------------------------------------ bencode (the DHT's messages), just enough
    struct BVal {
      char type = 0;                                    // 'i', 's', 'l', 'd'
      long long num = 0;
      std::string str;
      std::vector<BVal> list;
      std::vector<std::pair<std::string, BVal>> dict;

      const BVal* get(const char* key) const {
        for (const auto& kv : dict)
          if (kv.first == key)
            return &kv.second;
        return nullptr;
      }
    };

    // 11/11 (the review C1: "d4294967285:", 12 bytes, wrapped the length around on 32 bits: the walk read the same item
    // for ever, growing until the memory ran out and the room list's thread took the game down): a string's length is 1
    // to 5 digits right before its ':' and compared without adding; a number is '-' and digits only; a list or a
    // dictionary holds at most 256 items and a whole message 2048 values; each item moves the reading on
    bool parseValue(const std::string& s, size_t& at, BVal& out, int depth, uint32_t& values) {
      if (at >= s.size() || depth > 8 || ++values > 2048)
        return false;

      char c = s[at];

      if (c == 'i') {
        size_t e = at + 1;

        if (e < s.size() && s[e] == '-')
          e++;

        size_t digitsFrom = e;

        while (e < s.size() && e - digitsFrom < 20 && s[e] >= '0' && s[e] <= '9')
          e++;

        if (e == digitsFrom || e >= s.size() || s[e] != 'e')
          return false;

        out.type = 'i';
        out.num = std::strtoll(s.c_str() + at + 1, nullptr, 10);
        at = e + 1;
        return true;
      }

      if (c >= '0' && c <= '9') {
        size_t digits = 0;

        while (at + digits < s.size() && digits < 6 && s[at + digits] >= '0' && s[at + digits] <= '9')
          digits++;

        if (!digits || digits > 5 || at + digits >= s.size() || s[at + digits] != ':')
          return false;

        size_t n = size_t(std::strtoul(s.c_str() + at, nullptr, 10));
        size_t start = at + digits + 1;

        if (start > s.size() || n > s.size() - start)
          return false;

        out.type = 's';
        out.str.assign(s, start, n);
        at = start + n;
        return true;
      }

      if (c == 'l' || c == 'd') {
        out.type = c;
        at++;
        uint32_t items = 0;

        while (at < s.size() && s[at] != 'e') {
          size_t before = at;

          if (++items > 256)
            return false;

          if (c == 'l') {
            BVal v;
            if (!parseValue(s, at, v, depth + 1, values)) return false;
            out.list.push_back(std::move(v));
          } else {
            BVal k, v;
            if (!parseValue(s, at, k, depth + 1, values) || k.type != 's' || !parseValue(s, at, v, depth + 1, values)) return false;
            out.dict.emplace_back(std::move(k.str), std::move(v));
          }

          if (at <= before)
            return false;
        }

        if (at >= s.size()) return false;
        at++;
        return true;
      }

      return false;
    }

    bool parse(const std::string& s, size_t& at, BVal& out) {
      uint32_t values = 0;
      return parseValue(s, at, out, 0, values);
    }

    std::string bstr(const std::string& s) { return std::to_string(s.size()) + ":" + s; }
    std::string bstr(const uint8_t* p, size_t n) { return bstr(std::string(reinterpret_cast<const char*>(p), n)); }

    // ------------------------------------------------------------------ the rooms
    std::vector<std::pair<uint32_t, uint16_t>> g_found;
    // 11/11 (the review M4: any "FNL1!" from anywhere, at any time, went into the list: 16 false rooms hid the real ones,
    // or one named as a friend led to a stranger's co-op): a room's answer is taken only in the 3 s after our question,
    // from an address the DHT gave us or from a network one of our cards asked by broadcast; at most 2 rooms an address
    DWORD g_askedAt = 0;
    std::vector<std::pair<uint32_t, uint32_t>> g_askedNets;   // (network, mask), network order
    std::map<uint32_t, DWORD> g_answeredAt;                    // M3: our last answer to each address
    uint32_t g_refused = 0;
    DWORD    g_refusedSaidAt = 0;

    void refusedSay(const std::string& what) {
      g_refused++;
      DWORD now = GetTickCount();

      if (g_refused <= 10 || now - g_refusedSaidAt > 30000) {
        g_refusedSaidAt = now;
        vrNetThreadSay(true, str::format("VR: Net: Lobby: refused: ", what, " (", g_refused, " refused so far)"));
      }
    }

    bool privateIp(uint32_t ip) {
      uint8_t a = uint8_t(ip & 0xFF), b = uint8_t((ip >> 8) & 0xFF);
      return a == 10 || a == 26 || a == 127 || (a == 172 && b >= 16 && b < 32) || (a == 192 && b == 168) || (a == 169 && b == 254);
    }

    void heardRoom(uint32_t ip, uint16_t fromPort, const char* data, int n) {
      // "FNL1!" coopPort(2, network order) name...
      if (n < 7)
        return;

      DWORD now = GetTickCount();
      bool asked = g_askedAt && now - g_askedAt < 3000;
      bool known = false;

      for (const auto& f : g_found)
        known |= f.first == ip;

      for (const auto& net : g_askedNets)
        known |= (ip & net.second) == net.first;

      if (!asked || !known) {
        refusedSay(str::format("a room's answer from ", ipText(ip), ":", fromPort, !asked ? " not in the 3 s after our question" : " not an address we asked"));
        return;
      }

      uint16_t port = uint16_t((uint8_t(data[5]) << 8) | uint8_t(data[6]));
      std::string name(data + 7, size_t(n - 7));
      name.erase(std::remove_if(name.begin(), name.end(), [] (char ch) { return uint8_t(ch) < 32 || ch == '"'; }), name.end());

      if (name.size() > 24)
        name.resize(24);

      std::lock_guard<std::mutex> lock(g_roomsLock);

      for (VrNetRoom& room : g_rooms) {
        if (room.ip == ip && room.port == port) {
          room.seen = GetTickCount();
          room.name = name;
          return;
        }
      }

      uint32_t sameIp = 0;

      for (const VrNetRoom& room : g_rooms)
        sameIp += room.ip == ip ? 1 : 0;

      if (sameIp >= 2) {
        refusedSay(str::format("a third room at ", ipText(ip)));
        return;
      }

      if (g_rooms.size() >= 16)
        return;

      VrNetRoom room;
      room.ip = ip;
      room.port = port;
      room.name = name;
      room.address = ipText(ip);
      room.seen = GetTickCount();
      g_rooms.push_back(room);
      vrNetThreadSay(false, str::format("VR: Net: Lobby: a room found: '", name, "' at ", room.address, " (co-op port ", port, ")",
        privateIp(ip) ? "" : ", an internet address"));
    }

    // ------------------------------------------------------------------ the DHT
    struct Node {
      uint32_t ip;
      uint16_t port;
      uint8_t  id[20];
      bool     asked = false;
      std::string token;
    };

    std::vector<Node> g_nodes;          // the current lookup's
    uint16_t g_tid = 0;

    bool closer(const uint8_t* a, const uint8_t* b) {
      for (int i = 0; i < 20; i++) {
        uint8_t x = a[i] ^ LobbyKey[i], y = b[i] ^ LobbyKey[i];
        if (x != y)
          return x < y;
      }
      return false;
    }

    void addNode(uint32_t ip, uint16_t port, const uint8_t* id) {
      if (!ip || !port || g_nodes.size() >= 400)
        return;

      for (const Node& n : g_nodes)
        if (n.ip == ip && n.port == port)
          return;

      Node node;
      node.ip = ip;
      node.port = port;
      std::memcpy(node.id, id, 20);
      g_nodes.push_back(node);
    }

    void heardDht(uint32_t ip, uint16_t port, const std::string& data) {
      // 11/11 (the review C1/M4): only a node we asked is read
      bool asked = false;

      for (const Node& n : g_nodes)
        asked |= n.ip == ip && n.port == port && n.asked;

      if (!asked)
        return;

      BVal msg;
      size_t at = 0;

      if (!parse(data, at, msg) || msg.type != 'd')
        return;

      const BVal* r = msg.get("r");

      if (!r || r->type != 'd')
        return;

      g_dhtReplies++;

      // 11/11: how the node sees us: the public address (behind the user's CGNAT, the carrier's)
      if (const BVal* seen = msg.get("ip")) {
        if (seen->type == 's' && seen->str.size() == 6) {
          const uint8_t* b = reinterpret_cast<const uint8_t*>(seen->str.data());
          vrNetNotePublicSeen(str::format(uint32_t(b[0]), ".", uint32_t(b[1]), ".", uint32_t(b[2]), ".", uint32_t(b[3])));
        }
      }

      const BVal* id = r->get("id");
      const BVal* token = r->get("token");

      for (Node& n : g_nodes) {
        if (n.ip == ip && n.port == port) {
          if (token && token->type == 's')
            n.token = token->str;
          if (id && id->type == 's' && id->str.size() == 20)
            std::memcpy(n.id, id->str.data(), 20);
        }
      }

      if (const BVal* nodes = r->get("nodes")) {
        for (size_t i = 0; nodes->type == 's' && i + 26 <= nodes->str.size(); i += 26) {
          const uint8_t* p = reinterpret_cast<const uint8_t*>(nodes->str.data() + i);
          uint32_t nip;
          std::memcpy(&nip, p + 20, 4);
          addNode(nip, uint16_t((p[24] << 8) | p[25]), p);
        }
      }

      if (const BVal* values = r->get("values")) {
        for (const BVal& v : values->list) {
          if (v.type != 's' || v.str.size() != 6)
            continue;

          const uint8_t* p = reinterpret_cast<const uint8_t*>(v.str.data());
          uint32_t pip;
          std::memcpy(&pip, p, 4);
          uint16_t pport = uint16_t((p[4] << 8) | p[5]);
          bool seen = false;

          for (const auto& f : g_found)
            seen |= f.first == pip && f.second == pport;

          if (!seen && g_found.size() < 64)
            g_found.emplace_back(pip, pport);
        }
      }
    }

    // 11/11 (the review M3): a question answered only when at least as long as the answer, once per address every 2 s
    void answerAsk(const Addr4& from, int asked) {
      std::string reply(Answer, 5);
      uint16_t port = g_coopPort;
      reply += char(port >> 8);
      reply += char(port & 0xFF);
      reply += g_myName;

      if (size_t(asked) < reply.size()) {
        refusedSay(str::format("a question of ", asked, " bytes from ", ipText(from.ip), " (shorter than the answer: an older FNVVR?)"));
        return;
      }

      DWORD now = GetTickCount();
      auto last = g_answeredAt.find(from.ip);

      if (last != g_answeredAt.end() && now - last->second < 2000) {
        refusedSay(str::format("a question from ", ipText(from.ip), " under 2 s after the last"));
        return;
      }

      if (g_answeredAt.size() >= 512)
        g_answeredAt.clear();

      g_answeredAt[from.ip] = now;
      g_ws.sendto(g_sock, reply.data(), int(reply.size()), 0, &from, sizeof(from));
    }

    // Everything that comes for a while: the DHT's answers, rooms answering, players asking us
    void pump(DWORD ms) {
      DWORD until = GetTickCount() + ms;

      while (!g_quit && int(until - GetTickCount()) > 0) {
        // 11/11 (the review M1): the game quitting: nothing more done nor written
        if (vrNetGameQuitting()) {
          g_quit = true;
          break;
        }

        char buffer[2048];
        Addr4 from = { };
        int size = sizeof(from);
        int n = g_ws.recvfrom(g_sock, buffer, sizeof(buffer), 0, &from, &size);

        if (n <= 0) {
          // 11/11 (the review B2): 10060 is the 0.2 s wait over, 10054 an earlier question's "no one there"; anything
          // else (a socket that cannot read) is not spun on
          int error = g_ws.error();

          if (error != 10060 && error != 10054)
            Sleep(10);

          continue;
        }

        if (from.family != 2)
          continue;

        if (n >= 5 && std::memcmp(buffer, Ask, 5) == 0) {
          if (g_hosting)
            answerAsk(from, n);
        } else if (n >= 5 && std::memcmp(buffer, Answer, 5) == 0) {
          heardRoom(from.ip, netOrder(from.port), buffer, n);
        } else if (buffer[0] == 'd') {
          heardDht(from.ip, netOrder(from.port), std::string(buffer, size_t(n)));
        }
      }
    }

    std::string tid() {
      g_tid++;
      return std::string { char(g_tid >> 8), char(g_tid & 0xFF) };
    }

    void askPeers(const Node& n) {
      std::string q = "d1:ad2:id" + bstr(g_nodeId, 20) + "9:info_hash" + bstr(LobbyKey, 20) + "e1:q9:get_peers1:t" + bstr(tid()) + "1:y1:qe";
      sendTo(n.ip, n.port, q);
    }

    // The nodes nearest our key, asked in turn (Kademlia's walk): the hosts' addresses on the way
    bool lookup() {
      g_nodes.clear();
      g_found.clear();
      uint8_t zero[20] = { };

      static const struct { const char* host; uint16_t port; } Boot[] = {
        { "router.bittorrent.com", 6881 }, { "dht.transmissionbt.com", 6881 }, { "router.utorrent.com", 6881 }, { "dht.libtorrent.org", 25401 } };

      for (const auto& b : Boot) {
        struct HostEnt { char* name; char** aliases; short type; short length; char** list; };
        auto* he = reinterpret_cast<HostEnt*>(g_ws.host(b.host));

        if (he && he->list && he->list[0] && he->length == 4) {
          uint32_t ip;
          std::memcpy(&ip, he->list[0], 4);
          addNode(ip, b.port, zero);
        }
      }

      if (g_nodes.empty()) {
        vrNetThreadSay(true, "VR: Net: Lobby: the DHT's entry nodes not found (no internet, or DNS): only the LAN looked at");
        return false;
      }

      for (int round = 0; round < 10 && !g_quit; round++) {
        std::sort(g_nodes.begin(), g_nodes.end(), [] (const Node& a, const Node& b) { return closer(a.id, b.id); });
        int asked = 0;

        for (Node& n : g_nodes) {
          if (n.asked)
            continue;

          n.asked = true;
          askPeers(n);

          if (++asked >= 8)
            break;
        }

        if (!asked)
          break;

        pump(round < 2 ? 900 : 500);
      }

      uint32_t tokens = 0;
      for (const Node& n : g_nodes)
        tokens += n.token.empty() ? 0 : 1;

      vrNetThreadSay(false, str::format("VR: Net: Lobby: DHT walk: ", g_dhtReplies, " answers, ", g_nodes.size(), " nodes met, ", tokens, " tokens, ",
        g_found.size(), " addresses under our key"));
      g_dhtReplies = 0;
      return true;
    }

    void announce() {
      std::sort(g_nodes.begin(), g_nodes.end(), [] (const Node& a, const Node& b) { return closer(a.id, b.id); });
      int told = 0;

      for (const Node& n : g_nodes) {
        if (n.token.empty())
          continue;

        std::string q = "d1:ad2:id" + bstr(g_nodeId, 20) + "12:implied_porti0e9:info_hash" + bstr(LobbyKey, 20) + "4:porti"
          + std::to_string(LobbyPort) + "e5:token" + bstr(n.token) + "e1:q13:announce_peer1:t" + bstr(tid()) + "1:y1:qe";
        sendTo(n.ip, n.port, q);

        if (++told >= 8)
          break;
      }

      vrNetThreadSay(false, str::format("VR: Net: Lobby: this room announced to ", told, " DHT nodes (of ", g_nodes.size(), " met)"));
    }

    // 11/11 (the friend did not find the room over Radmin: 255.255.255.255 leaves by one network card only, here not Radmin's):
    // each card's own broadcast (Radmin's 26.255.255.255, the home LAN's 192.168.x.255, ...)
    std::vector<uint32_t> cardBroadcasts() {
      std::vector<uint32_t> out;
      using AdaptersFn = DWORD (__stdcall*)(void*, ULONG*);
      static AdaptersFn adapters = [] {
        HMODULE dll = LoadLibraryA("iphlpapi.dll");
        return dll ? reinterpret_cast<AdaptersFn>(GetProcAddress(dll, "GetAdaptersInfo")) : nullptr;
      }();

      if (!adapters)
        return out;

      ULONG size = 0;
      adapters(nullptr, &size);

      if (!size || size > 1024 * 1024)
        return out;

      std::vector<uint8_t> buffer(size);

      if (adapters(buffer.data(), &size) != 0)
        return out;

      static bool said = false;

      // IP_ADAPTER_INFO (32-bit): Next 0, ComboIndex 4, AdapterName[260] 8, Description[132] 0x10C, AddressLength 0x190,
      // Address[8] 0x194, Index 0x19C, Type 0x1A0, DhcpEnabled 0x1A4, CurrentIpAddress 0x1A8, IpAddressList 0x1AC
      // (IP_ADDR_STRING { Next, IpAddress[16], IpMask[16], Context }). 11/11: it was read at 0x1B0, 4 bytes off: a crash.
      const uint8_t* end = buffer.data() + buffer.size();
      int cards = 0;

      for (const uint8_t* a = buffer.data(); a && cards < 32; a = *reinterpret_cast<const uint8_t* const*>(a), cards++) {
        if (a < buffer.data() || a + 0x1AC + 40 > end)
          break;

        const char* name = reinterpret_cast<const char*>(a + 0x10C);
        int ips = 0;

        for (const uint8_t* ip = a + 0x1AC; ip && ips < 16; ip = *reinterpret_cast<const uint8_t* const*>(ip), ips++) {
          if (ip < buffer.data() || ip + 40 > end)
            break;

          std::string address(reinterpret_cast<const char*>(ip + 4), strnlen(reinterpret_cast<const char*>(ip + 4), 16));
          std::string mask(reinterpret_cast<const char*>(ip + 20), strnlen(reinterpret_cast<const char*>(ip + 20), 16));
          unsigned long a4 = g_inetAddr ? g_inetAddr(address.c_str()) : 0;
          unsigned long m4 = g_inetAddr ? g_inetAddr(mask.c_str()) : 0;

          if (!a4 || a4 == 0xFFFFFFFFul || !m4)
            continue;

          uint32_t broadcast = uint32_t(a4 | ~m4);
          out.push_back(broadcast);

          if (g_askedNets.size() < 64)
            g_askedNets.emplace_back(uint32_t(a4 & m4), uint32_t(m4));

          if (!said)
            vrNetThreadSay(false, str::format("VR: Net: Lobby: network card '", std::string(name, strnlen(name, 132)), "' ", address, "/", mask, ": rooms asked at ", ipText(broadcast)));
        }
      }

      said = true;
      return out;
    }

    void askRooms() {
      std::string ask(Ask, 5);
      ask.resize(AskSize, '\0');
      g_askedAt = GetTickCount();
      g_askedNets.clear();

      for (const auto& f : g_found)
        sendTo(f.first, f.second, ask);

      // The LAN (and Radmin VPN's network, which carries broadcasts): every card's, and the general one
      for (uint32_t broadcast : cardBroadcasts())
        sendTo(broadcast, LobbyPort, ask);

      sendTo(0xFFFFFFFFu, LobbyPort, ask);
      pump(1500);
    }

    void runBody() {
      if (!load()) {
        vrNetThreadSay(true, "VR: Net: Lobby: Winsock not loaded");
        return;
      }

      g_sock = g_ws.socket(2, 2, 17);

      if (g_sock == NoSocket)
        return;

      DWORD wait = 200;
      int on = 1;
      g_ws.setopt(g_sock, 0xFFFF, 0x1006, reinterpret_cast<const char*>(&wait), sizeof(wait));
      g_ws.setopt(g_sock, 0xFFFF, 0x0020, reinterpret_cast<const char*>(&on), sizeof(on));   // broadcast

      // 11/11 (the review B2): no "connection reset" from an ICMP "port unreachable" (SIO_UDP_CONNRESET off)
      if (g_ws.ioctl) {
        BOOL off = FALSE;
        DWORD got = 0;
        g_ws.ioctl(g_sock, 0x9800000Cu, &off, sizeof(off), nullptr, 0, &got, nullptr, nullptr);
      }

      Addr4 any = { 2, netOrder(LobbyPort), 0, { } };

      if (g_ws.bind(g_sock, &any, sizeof(any)) != 0) {
        vrNetThreadSay(true, str::format("VR: Net: Lobby: UDP ", LobbyPort, " taken (error ", g_ws.error(), "): looking from another port, rooms not answered here"));
        Addr4 other = { 2, 0, 0, { } };
        g_ws.bind(g_sock, &other, sizeof(other));
      } else {
        vrNetThreadSay(false, str::format("VR: Net: Lobby: on UDP ", LobbyPort, " (rooms by the DHT and the LAN, no Steam)"));
      }

      DWORD nextLook = 0, nextAnnounce = 0;

      uint32_t failures = 0;

      while (!g_quit && !vrNetGameQuitting()) {
        // 11/11 (the review C1/M1): nothing thrown here ever leaves this thread (std::terminate would take the game down)
        try {
          DWORD now = GetTickCount();

          if (g_hosting && int(now - nextAnnounce) >= 0) {
            nextAnnounce = now + 10 * 60 * 1000;
            if (lookup())
              announce();
          }

          bool wanted = g_searchNow.exchange(false);

          if (!g_hosting && (wanted || (int(now - nextLook) >= 0 && int(g_lookUntil.load() - now) > 0))) {
            nextLook = now + 60 * 1000;
            g_searching = true;
            bool dht = lookup();
            askRooms();
            std::lock_guard<std::mutex> lock(g_roomsLock);
            g_rooms.erase(std::remove_if(g_rooms.begin(), g_rooms.end(), [] (const VrNetRoom& r) { return GetTickCount() - r.seen > 3 * 60 * 1000; }), g_rooms.end());
            if (!g_quit)
            vrNetThreadSay(false, str::format("VR: Net: Lobby: looked for rooms (", dht ? "DHT + LAN" : "LAN only", "): ", g_found.size(), " addresses under our key, ",
              g_rooms.size(), " rooms answering"));
            g_searching = false;
          }

          pump(500);
        } catch (const std::exception& e) {
          g_searching = false;
          vrNetThreadSay(true, str::format("VR: Net: Lobby: an error in the room list's thread (", e.what(), "): going on"));

          if (++failures > 20)
            break;

          Sleep(1000);
        } catch (...) {
          g_searching = false;
          vrNetThreadSay(true, "VR: Net: Lobby: an unknown error in the room list's thread: going on");

          if (++failures > 20)
            break;

          Sleep(1000);
        }
      }

      g_ws.close(g_sock);
      g_sock = NoSocket;
    }

    void run() {
      try {
        runBody();
      } catch (...) {
        // Nothing written: the Logger is not to be taken here (the game may be going down)
      }
    }

  }


  void vrNetLobbyStart() {
    if (g_started.exchange(true))
      return;

    // 11/11 (the review M3: the Windows login name went to whoever asked): New Vegas Co-op's own player name (NVCoop.ini
    // [Coop] Name, the one the friends see in the co-op anyway), else "FNVVR"; printable letters only, at most 24
    {
      char exe[MAX_PATH] = { };
      GetModuleFileNameA(nullptr, exe, MAX_PATH);
      std::string ini(exe);
      ini = ini.substr(0, ini.find_last_of("\\/") + 1) + "Data\\NVSE\\Plugins\\NVCoop.ini";
      char name[64] = { };
      GetPrivateProfileStringA("Coop", "Name", "", name, sizeof(name), ini.c_str());
      std::string nick;

      for (const char* c = name; *c && nick.size() < NameMost; c++) {
        if (uint8_t(*c) >= 32 && uint8_t(*c) < 127 && *c != '"')
          nick += *c;
      }

      while (!nick.empty() && nick.back() == ' ')
        nick.pop_back();

      g_myName = nick.empty() || nick == "Player" ? "FNVVR" : nick;
      Logger::info(str::format("VR: Net: Lobby: this PC's room is named '", g_myName, "' (NVCoop.ini Name, never the Windows user's)"));
    }

    for (uint8_t& b : g_nodeId)
      b = uint8_t(std::rand() ^ GetTickCount() ^ (GetCurrentProcessId() * 31));

    // 11/11 (the review M1: at exit the other threads are already gone, the 0.4 s only made the game slower to close):
    // the thread stops itself when the game says it quits (OSGlobals' quitGame, read every 0.2 s), writes the log only
    // through the game's thread (vrNetThreadLogDrain) and never takes the Logger's lock; this only says it too
    std::atexit([] { g_quit = true; });
    std::thread(run).detach();
  }


  void vrNetLobbyHosting(bool hosting, uint16_t coopPort) {
    if (hosting != g_hosting.load())
      Logger::info(hosting ? "VR: Net: Lobby: this PC hosts: its room listed (DHT, LAN)" : "VR: Net: Lobby: not hosting: no room listed");

    g_coopPort = coopPort;
    g_hosting = hosting;

    // 11/11 (the review M6): the thread started by hosting, never by just not hosting
    if (hosting)
      vrNetLobbyStart();
  }


  void vrNetLobbySearch() {
    g_lookUntil = GetTickCount() + 10 * 60 * 1000;
    g_searchNow = true;
    vrNetLobbyStart();
  }


  std::vector<VrNetRoom> vrNetLobbyRooms() {
    std::vector<VrNetRoom> rooms;

    // 11/11 (one connection): our relay server's rooms first (only FNVVR's games, no junk), then the DHT's/LAN's
    if (vrNvcoopHasApi2()) {
      VrNvcoopRoom found[40] = { };
      uint32_t count = std::min<uint32_t>(vrNvcoopListRooms(found, 40), 40);
      static uint32_t said = 0xFFFFFFFF;

      if (count != said) {
        said = count;
        Logger::info(str::format("VR: Net: Lobby: ", count, " room(s) on our relay server"));
      }

      for (uint32_t i = 0; i < count; i++) {
        VrNetRoom room;
        room.server = true;
        std::memcpy(room.serverId, found[i].id, sizeof(room.serverId));
        found[i].name[sizeof(found[i].name) - 1] = 0;
        room.name = found[i].name;
        room.address = "servidor";
        room.port = 27960;
        room.players = found[i].players;
        room.locked = found[i].locked != 0;
        room.seen = GetTickCount() - std::min<uint32_t>(found[i].seenAgoMs, 60000);
        rooms.push_back(room);
      }
    }

    std::lock_guard<std::mutex> lock(g_roomsLock);
    rooms.insert(rooms.end(), g_rooms.begin(), g_rooms.end());
    return rooms;
  }


  // 11/11 (the review M1): the room list's and UPnP's threads never take the Logger's lock (killed by the game's exit while
  // holding it, the DLL's own exit would wait on it for ever): their lines are kept here and written by the game's thread
  namespace {
    std::mutex g_sayLock;
    std::vector<std::pair<bool, std::string>> g_says;
    uint32_t g_saysDropped = 0;
  }


  void vrNetThreadSay(bool warn, const std::string& text) {
    if (vrNetGameQuitting())
      return;

    std::lock_guard<std::mutex> lock(g_sayLock);

    if (g_says.size() >= 128) {
      g_saysDropped++;
      return;
    }

    g_says.emplace_back(warn, text);
  }


  void vrNetThreadLogDrain() {
    std::vector<std::pair<bool, std::string>> says;
    uint32_t dropped = 0;

    {
      std::lock_guard<std::mutex> lock(g_sayLock);

      if (g_says.empty() && !g_saysDropped)
        return;

      says.swap(g_says);
      dropped = g_saysDropped;
      g_saysDropped = 0;
    }

    for (const auto& s : says) {
      if (s.first)
        Logger::warn(s.second);
      else
        Logger::info(s.second);
    }

    if (dropped)
      Logger::warn(str::format("VR: Net: ", dropped, " lines of the room list's and UPnP's threads not written (too many at once)"));
  }


  // 21/11: d3d9.vrQuitCheckCached: vrNetGameQuitting runs at every present (three a frame: both eyes and the panel's); the
  // OSGlobals object (made at the start, kept to the end) checked by VirtualQuery once for each value of its pointer
  namespace {
    bool      g_quitCheckCached = false;
    uintptr_t g_quitCheckedOs   = 0;
  }

  void vrNetQuitCheckCachedConfigure(bool enabled) {
    g_quitCheckCached = enabled;
    Logger::info(enabled ? "VR: d3d9.vrQuitCheckCached ON (test): the quit flag's memory checked once, not at every present"
                         : "VR: d3d9.vrQuitCheckCached off: the quit flag's memory checked at every present, as before");
  }


  bool vrNetGameQuitting() {
    static std::atomic<bool> quitting { false };

    if (quitting || g_quit)
      return true;

    // OSGlobals* (0x011DEA0C, in the executable's data); its quitGame at +1 (fnv-decomp OSGlobals.h)
    uintptr_t os = *reinterpret_cast<const volatile uintptr_t*>(0x011DEA0C);

    if (!os)
      return false;

    if (!g_quitCheckCached || os != g_quitCheckedOs) {
      MEMORY_BASIC_INFORMATION info = { };

      if (!VirtualQuery(reinterpret_cast<const void*>(os + 1), &info, sizeof(info)) || info.State != MEM_COMMIT
       || (info.Protect & (PAGE_NOACCESS | PAGE_GUARD)))
        return false;

      g_quitCheckedOs = os;
    }

    if (!*reinterpret_cast<const volatile uint8_t*>(os + 1))
      return false;

    quitting = true;
    return true;
  }


  // ------------------------------------------------------------------ the main menu's button (as MODWVR's MULTIPLAYER)
  // 11/11 (user: "put it here", the main menu; "copy the guy"): MODWVR adds its button by taking the start menu's option
  // set-up call (0x7CB886: the game's own call, then one option more made by the game's constructor and moved after Load).
  // Same here: "Salas Online" after Load; it shows the game's message box with the rooms found, and a room picked is joined
  // through New Vegas Co-op's own Join Co-op (its JoinAddress set first).
  namespace {
    constexpr uintptr_t MenuSetupCall  = 0x007CB886;
    constexpr uintptr_t GameAlloc      = 0x00401000;
    constexpr uintptr_t OptionMake     = 0x007CE620;
    constexpr uintptr_t OptionsAppend  = 0x007CB2E0;
    constexpr uintptr_t MainOptions    = 0x011DAB88;   // its items at +4, its count at +8
    constexpr uintptr_t LoadCallback   = 0x007D0680;
    constexpr uintptr_t ShowMessageBox = 0x00703E80;
    constexpr uintptr_t InterfaceRoot  = 0x011D8A80;   // its message box's button pressed at +0xE4

    using SetupFn  = void (__fastcall*)(uintptr_t, uintptr_t);
    using AllocFn  = void* (__cdecl*)(uint32_t);
    using MakeFn   = void* (__thiscall*)(void*, const char*, void (__cdecl*)(), uint32_t);
    using AppendFn = void (__thiscall*)(void*, void**);
    using MsgFn    = bool (__cdecl*)(const char*, const char*, const char*, void*, int, int, float, float, const char*, ...);

    uintptr_t g_setupOriginal = 0;
    // 11/11 (the rooms' screen): asked to open (by whom), and when the renderer last could show it
    std::atomic<bool>        g_screenAsked { false };
    std::atomic<const char*> g_screenFrom { "" };
    std::atomic<ULONGLONG>   g_screenAliveAt { 0 };
    std::atomic<bool>        g_pvpAsked { false };
    std::atomic<const char*> g_pvpFrom { "" };
    // The address our last join was for
    std::string g_joinAddress;
    std::vector<VrNetRoom> g_boxRooms;
    std::string g_boxText;

    void __cdecl roomPicked();

    void showRooms() {
      g_boxRooms = vrNetLobbyRooms();

      if (g_boxRooms.size() > 7)
        g_boxRooms.resize(7);

      g_boxText = "SALAS ONLINE (sem Steam)\n";
      std::string mine = vrNetPublicAddress();

      if (g_boxRooms.empty())
        g_boxText += "\nNenhuma sala achada ainda. Quem hospeda: Host Co-op > Steam friends, and by IP address. A busca leva uns segundos: use Procurar de novo.";
      else
        g_boxText += "\nEscolha a sala para entrar:";

      if (!mine.empty())
        g_boxText += "\n\nMeu IP (quando hospedo): " + mine;

      static std::string labels[7];
      const char* b[9] = { };
      size_t n = 0;

      for (size_t i = 0; i < g_boxRooms.size(); i++) {
        labels[i] = g_boxRooms[i].name + " - " + g_boxRooms[i].address;
        b[n++] = labels[i].c_str();
      }

      b[n++] = "Procurar de novo";
      b[n++] = "Fechar";

      auto show = reinterpret_cast<MsgFn>(ShowMessageBox);
      show(g_boxText.c_str(), nullptr, nullptr, reinterpret_cast<void*>(&roomPicked), 0, 0x17, 0.0f, 0.0f,
        b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7], b[8], nullptr);
      Logger::info(str::format("VR: Net: Lobby: the rooms' box shown (", g_boxRooms.size(), " rooms)"));
    }

    // New Vegas Co-op's own option (found by its text on the main menu: "Join Co-op", "Host Co-op"), run as if clicked
    bool coopOption(const char* wanted) {
      // 11/11 (user: "no sense in having Host Co-op and Join Co-op, we have Salas Online"): New Vegas Co-op fnvvr4 keeps
      // them off the main menu; they are run through the bridge
      {
        bool host = std::strstr(wanted, "Host") != nullptr;
        int asked = host ? vrNvcoopRequestHost() : vrNvcoopRequestJoin();

        if (asked >= 0) {
          Logger::info(str::format("VR: Net: Lobby: New Vegas Co-op's ", wanted, asked ? " run through the bridge" : " refused by the bridge"));

          if (asked)
            return true;
        }
      }

      auto items = *reinterpret_cast<uintptr_t**>(MainOptions + 4);
      uint32_t count = *reinterpret_cast<uint32_t*>(MainOptions + 8);

      for (uint32_t i = 0; items && i < count && i < 64; i++) {
        uintptr_t option = items[i];
        const char* text = option ? *reinterpret_cast<const char**>(option + 4) : nullptr;
        auto callback = option ? *reinterpret_cast<void (__cdecl**)()>(option + 8) : nullptr;

        if (text && callback && !IsBadStringPtrA(text, 32) && std::strstr(text, wanted)) {
          Logger::info(str::format("VR: Net: Lobby: New Vegas Co-op's ", wanted, " run"));
          callback();
          return true;
        }
      }

      Logger::warn(str::format("VR: Net: Lobby: New Vegas Co-op's ", wanted, " not found on the main menu (", count, " options): click it"
        " (JoinAddress is set for a join)"));
      return false;
    }

    bool coopJoin() {
      return coopOption("Join Co-op");
    }

    // 11/11 (plano A; NVCoop.log: eight "Main menu: Join Co-op" in two minutes, each "Leaving co-op" and joining again):
    // a join under way is not started again. Under way: our own Join Co-op run less than 20 s ago, or New Vegas Co-op's
    // log's last word on joining ("Comparing mods", "joining the host", "Connected to host") less than 25 s old and not
    // ended ("Joined", "Couldn't reach", "Leaving co-op"). What tells it is said.
    ULONGLONG g_joinRunAt = 0;

    int secondsOfDay(const char* line) {
      // "HH:MM:SS.mmm ..."
      if (std::strlen(line) < 8 || line[2] != ':' || line[5] != ':')
        return -1;

      for (int i : { 0, 1, 3, 4, 6, 7 }) {
        if (line[i] < '0' || line[i] > '9')
          return -1;
      }

      return ((line[0] - '0') * 10 + (line[1] - '0')) * 3600 + ((line[3] - '0') * 10 + (line[4] - '0')) * 60
           + (line[6] - '0') * 10 + (line[7] - '0');
    }

    bool joinUnderWay(std::string& why) {
      ULONGLONG now = GetTickCount64();

      // Just run: New Vegas Co-op may not have written its first line yet
      if (g_joinRunAt && now - g_joinRunAt < 5000) {
        why = str::format("our Join Co-op run ", (now - g_joinRunAt), " ms ago");
        return true;
      }

      if (g_joinRunAt && now - g_joinRunAt < 20000) {
        why = str::format("our Join Co-op run ", (now - g_joinRunAt) / 1000, " s ago");
        // Unless New Vegas Co-op already told it ended (below)
      }

      char exe[MAX_PATH] = { };
      GetModuleFileNameA(nullptr, exe, MAX_PATH);
      std::string path = exe;
      path = path.substr(0, path.find_last_of('\\') + 1) + "NVCoop.log";
      HANDLE file = CreateFileA(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);

      if (file == INVALID_HANDLE_VALUE)
        return !why.empty();

      LARGE_INTEGER size = { };
      GetFileSizeEx(file, &size);
      LONGLONG from = size.QuadPart > 16384 ? size.QuadPart - 16384 : 0;
      LARGE_INTEGER at = { };
      at.QuadPart = from;
      SetFilePointerEx(file, at, nullptr, FILE_BEGIN);
      std::string tail(size_t(size.QuadPart - from), '\0');
      DWORD got = 0;

      if (!tail.empty())
        ReadFile(file, &tail[0], DWORD(tail.size()), &got, nullptr);

      CloseHandle(file);
      tail.resize(got);

      // The last line about joining
      static const char* const going[] = { "Comparing mods with the host", "joining the host", "Joining the host", "Connected to host" };
      static const char* const ended[] = { "Joined ", "Couldn't reach", "Leaving co-op", "couldn't reach" };
      std::string last;
      bool lastGoing = false;
      size_t start = 0;

      while (start < tail.size()) {
        size_t end = tail.find('\n', start);

        if (end == std::string::npos)
          end = tail.size();

        std::string line = tail.substr(start, end - start);
        start = end + 1;

        for (const char* g : going) {
          if (line.find(g) != std::string::npos) {
            last = line;
            lastGoing = true;
          }
        }

        for (const char* e : ended) {
          if (line.find(e) != std::string::npos) {
            last = line;
            lastGoing = false;
          }
        }
      }

      if (last.empty())
        return !why.empty();

      if (!lastGoing) {
        // New Vegas Co-op said the join ended (or left): a pick now is a new one
        why.clear();
        return false;
      }

      SYSTEMTIME local = { };
      GetLocalTime(&local);
      int nowS = local.wHour * 3600 + local.wMinute * 60 + local.wSecond;
      int thenS = secondsOfDay(last.c_str());

      if (thenS < 0)
        return !why.empty();

      int ago = (nowS - thenS + 86400) % 86400;

      if (ago < 25) {
        while (!last.empty() && (last.back() == '\r' || last.back() == '\n'))
          last.pop_back();
        why = str::format("New Vegas Co-op's log ", ago, " s ago: '", last.substr(0, 120), "'");
        return true;
      }

      return !why.empty();
    }

    // A room joined: its address in JoinAddress, then the co-op's Join Co-op unless a join is under way.
    // 0 run, 1 a join already under way, 2 Join Co-op not found
    int joinRoom(const VrNetRoom& room, std::string& why) {
      // 11/11 (one connection): a room on our server: New Vegas Co-op joins it by its id (the server introduces the two,
      // opens the NAT or relays): no address, no Radmin
      if (room.server) {
        if (joinUnderWay(why)) {
          Logger::info(str::format("VR: Net: Lobby: a join is already under way (", why, "): '", room.name, "' not joined now"));
          return 1;
        }

        Logger::info(str::format("VR: Net: Lobby: joining '", room.name, "' through our relay server"));
        g_joinRunAt = GetTickCount64();
        return vrNvcoopJoinRoom(room.serverId, nullptr) ? 0 : 2;
      }

      std::string address = room.port != 27960 ? room.address + ":" + std::to_string(room.port) : room.address;
      vrNetCoopJoinSet(address);

      if (joinUnderWay(why)) {
        Logger::info(str::format("VR: Net: Lobby: a join is already under way (", why, "): Join Co-op not run again (JoinAddress set to ",
          address, " for the next one)"));
        return 1;
      }

      g_joinAddress = address;
      g_joinRunAt = GetTickCount64();
      return coopJoin() ? 0 : 2;
    }

    void __cdecl roomPicked() {
      uintptr_t root = *reinterpret_cast<uintptr_t*>(InterfaceRoot);
      uint32_t button = root ? *reinterpret_cast<uint8_t*>(root + 0xE4) : 0xFFu;
      Logger::info(str::format("VR: Net: Lobby: the rooms' box: button ", button));

      if (button < g_boxRooms.size()) {
        std::string why;
        joinRoom(g_boxRooms[button], why);
      } else if (button == g_boxRooms.size()) {
        vrNetLobbySearch();
      }
    }

    // 11/11 (user: "a server list like MODWVR's"): the rooms' screen in VR; the game's message box when the renderer could
    // not show it lately (no VR frame with the head tracked, no font, a failure to draw it)
    void __cdecl roomsOption() {
      vrNetLobbySearch();
      ULONGLONG alive = g_screenAliveAt.load();

      if (alive && GetTickCount64() - alive < 1500) {
        vrNetLobbyScreenRequest("the main menu's Salas Online");
        return;
      }

      Logger::info(str::format("VR: Net: Lobby screen: not available (", alive ? "no VR frame able to show it for " + std::to_string((GetTickCount64() - alive) / 1000) + " s"
        : std::string("never able to show it"), "): the rooms' message box instead"));
      showRooms();
    }

    // 15/11 (PvP stage 1): the main menu's "PvP": the PvP screen (only in VR; nothing else to show without it)
    void __cdecl pvpOption() {
      ULONGLONG alive = g_screenAliveAt.load();

      if (alive && GetTickCount64() - alive < 1500) {
        vrNetPvpScreenRequest("the main menu's PvP");
        return;
      }

      Logger::warn("VR: PvP: the main menu's PvP pressed, but no VR frame can show its screen now");
    }

    void addButton() {
      // 11/11 (the review B8): not twice, if the game keeps the list between two visits of the main menu
      {
        auto items = *reinterpret_cast<uintptr_t**>(MainOptions + 4);
        uint32_t count = *reinterpret_cast<uint32_t*>(MainOptions + 8);

        for (uint32_t i = 0; items && i < count && i < 64; i++) {
          if (items[i] && *reinterpret_cast<uintptr_t*>(items[i] + 8) == reinterpret_cast<uintptr_t>(&roomsOption)) {
            static bool said = false;

            if (!said) {
              said = true;
              Logger::info("VR: Net: Lobby: Salas Online already on the main menu: not added again");
            }

            return;
          }
        }
      }

      void* mem = reinterpret_cast<AllocFn>(GameAlloc)(0x10);

      if (!mem)
        return;

      void* option = reinterpret_cast<MakeFn>(OptionMake)(mem, "Salas Online", &roomsOption, 3);
      reinterpret_cast<AppendFn>(OptionsAppend)(reinterpret_cast<void*>(MainOptions), &option);

      // After Load, as MODWVR's
      auto items = *reinterpret_cast<uintptr_t**>(MainOptions + 4);
      uint32_t count = *reinterpret_cast<uint32_t*>(MainOptions + 8);
      uint32_t load = count, ours = count;

      for (uint32_t i = 0; items && i < count; i++) {
        if (items[i] && *reinterpret_cast<uintptr_t*>(items[i] + 8) == LoadCallback)
          load = i;
        if (items[i] == reinterpret_cast<uintptr_t>(option))
          ours = i;
      }

      if (load < count && ours < count && ours > load + 1) {
        for (uint32_t i = ours; i > load + 1; i--)
          items[i] = items[i - 1];
        items[load + 1] = reinterpret_cast<uintptr_t>(option);
      }

      Logger::info(str::format("VR: Net: Lobby: Salas Online added to the main menu (", load < count ? "after Load" : "at the end", ", ", count, " options)"));

      // 15/11 (PvP stage 1): "PvP" right under it, its own screen (never the co-op rooms'); off with d3d9.vrMatchModes
      if (!vrNetMatchEnabled())
        return;

      void* pvpMem = reinterpret_cast<AllocFn>(GameAlloc)(0x10);

      if (!pvpMem)
        return;

      void* pvp = reinterpret_cast<MakeFn>(OptionMake)(pvpMem, "PvP", &pvpOption, 3);
      reinterpret_cast<AppendFn>(OptionsAppend)(reinterpret_cast<void*>(MainOptions), &pvp);
      items = *reinterpret_cast<uintptr_t**>(MainOptions + 4);
      count = *reinterpret_cast<uint32_t*>(MainOptions + 8);
      uint32_t rooms = count, pvpAt = count;

      for (uint32_t i = 0; items && i < count; i++) {
        if (items[i] == reinterpret_cast<uintptr_t>(option))
          rooms = i;
        if (items[i] == reinterpret_cast<uintptr_t>(pvp))
          pvpAt = i;
      }

      if (rooms < count && pvpAt < count && pvpAt > rooms + 1) {
        for (uint32_t i = pvpAt; i > rooms + 1; i--)
          items[i] = items[i - 1];
        items[rooms + 1] = reinterpret_cast<uintptr_t>(pvp);
      }

      Logger::info(str::format("VR: PvP: added to the main menu (", rooms < count ? "after Salas Online" : "at the end", ")"));
    }

    void __fastcall menuSetupHook(uintptr_t ecx, uintptr_t edx) {
      reinterpret_cast<SetupFn>(g_setupOriginal)(ecx, edx);
      addButton();
    }
  }


  bool vrNetLobbyIsHosting() {
    return g_hosting;
  }


  bool vrNetLobbySearching() {
    return !g_hosting && (g_searching || g_searchNow);
  }


  int vrNetLobbyJoin(const VrNetRoom& room, std::string& why) {
    return joinRoom(room, why);
  }


  bool vrNetLobbyHost() {
    return coopOption("Host Co-op");
  }


  bool vrNetLobbyJoinDialog() {
    return coopOption("Join Co-op");
  }


  bool vrNetLobbyJoinUnderWay(std::string& why, std::string& address) {
    bool going = joinUnderWay(why);
    address = g_joinAddress;
    return going;
  }


  void vrNetLobbyScreenRequest(const char* from) {
    g_screenFrom = from;
    g_screenAsked = true;
    Logger::info(str::format("VR: Net: Lobby screen: asked to open (", from, ")"));
  }


  void vrNetPvpScreenRequest(const char* from) {
    g_pvpFrom = from;
    g_pvpAsked = true;
    Logger::info(str::format("VR: PvP: screen asked to open (", from, ")"));
  }


  bool vrNetPvpScreenTakeRequest(std::string& from) {
    if (!g_pvpAsked.exchange(false))
      return false;

    from = g_pvpFrom.load();
    return true;
  }


  bool vrNetLobbyScreenTakeRequest(std::string& from) {
    if (!g_screenAsked.exchange(false))
      return false;

    from = g_screenFrom.load();
    return true;
  }


  void vrNetLobbyScreenAlive() {
    g_screenAliveAt = GetTickCount64();
  }


  // ------------------------------------------------------------------ the cells' script lists, guarded
  // 11/11 (plano A; fnvvr_crash.log 00:15, 00:29, 00:33, 00:47 and 21:12 the day before, two seconds after New Vegas
  // Co-op's "Removed N co-op character(s) left in the save"): the game's scripts pass (0x455490) runs each loaded cell's
  // scripted references (TESObjectCELL 0x54C740: the list at its render data (+0xC4) + 0x4C, each through 0x565870),
  // and one of them was freed memory (4D1CD5A0 each time: its vtable C69A8BF2 or 0B540328, its form type 4C or 80):
  // FalloutNV+0x159456 / +0x117A. The calls to 0x54C740 from the scripts pass go through us first: a reference whose
  // vtable is not in the game's executable or whose form type is not a reference's (0x3A-0x40, 0x69 a continuous beam) is taken out of the list
  // (unlinked, its node left as it is: not freed by us), said in the log each time (rate-limited).
  namespace {
    constexpr uintptr_t CellScriptsRun   = 0x0054C740;
    constexpr uintptr_t ScriptsPassStart = 0x00455490;
    constexpr uintptr_t ScriptsPassEnd   = 0x00455700;

    using CellRunFn = bool (__thiscall*)(void* cell, int ignore3D, int ignoreActors);

    uintptr_t g_exeStart = 0;
    uintptr_t g_exeEnd   = 0;
    uint32_t  g_cellSkipped = 0;
    uint32_t  g_cellSaid = 0;
    ULONGLONG g_cellSayAt = 0;

    bool refLooksValid(uintptr_t ref, uint32_t& vtable, uint32_t& type) {
      vtable = 0;
      type = 0xFFFFFFFFu;

      if (!VrGameMemory::readable(ref, 0x24))
        return false;

      vtable = *reinterpret_cast<const uint32_t*>(ref);
      type   = *reinterpret_cast<const uint8_t*>(ref + 4);
      return vtable >= g_exeStart && vtable < g_exeEnd && ((type >= 0x3A && type <= 0x40) || type == 0x69);
    }

    void cellSaid(uintptr_t cell, uintptr_t ref, uint32_t vtable, uint32_t type, const char* what) {
      g_cellSkipped++;
      ULONGLONG now = GetTickCount64();

      if (g_cellSaid < 20) {
        g_cellSaid++;
        Logger::warn(str::format("VR: Net: a freed reference left in a cell's script list: ", what, " (cell ", std::hex, cell,
          ", reference at ", ref, ", vtable ", vtable, ", form type ", type, std::dec, "; ", g_cellSkipped, " so far)"));
      } else if (now >= g_cellSayAt) {
        g_cellSayAt = now + 10000;
        Logger::warn(str::format("VR: Net: freed references in the cells' script lists: ", g_cellSkipped, " taken out so far"));
      }
    }

    void cleanCellScripts(uintptr_t cell) {
      if (!cell || !VrGameMemory::readable(cell + 0xC4, 4))
        return;

      uintptr_t render = *reinterpret_cast<const uint32_t*>(cell + 0xC4);

      if (!render || !VrGameMemory::readable(render + 0x4C, 8))
        return;

      uintptr_t head = render + 0x4C;
      uintptr_t prev = 0;
      uintptr_t node = head;

      for (uint32_t i = 0; node && i < 8192; i++) {
        uintptr_t item = *reinterpret_cast<const uint32_t*>(node);
        uintptr_t next = *reinterpret_cast<const uint32_t*>(node + 4);
        uint32_t vtable = 0, type = 0;

        // A list cut by a node we cannot read: ended at the last good one
        if (next && !VrGameMemory::readable(next, 8)) {
          *reinterpret_cast<uint32_t*>(node + 4) = 0;
          cellSaid(cell, next, 0, 0, "its next node unreadable: the list ended before it");
          next = 0;
        }

        if (item && !refLooksValid(item, vtable, type)) {
          if (node == head) {
            // The head is in the render data: the next node's item and link moved into it (that node left, not freed)
            if (next) {
              *reinterpret_cast<uint32_t*>(node)     = *reinterpret_cast<const uint32_t*>(next);
              *reinterpret_cast<uint32_t*>(node + 4) = *reinterpret_cast<const uint32_t*>(next + 4);
            } else {
              *reinterpret_cast<uint32_t*>(node) = 0;
            }

            cellSaid(cell, item, vtable, type, "skipped (the list's first)");
            continue;   // the head again, with what was next
          }

          *reinterpret_cast<uint32_t*>(prev + 4) = next;
          cellSaid(cell, item, vtable, type, "skipped");
          node = next;
          continue;
        }

        prev = node;
        node = next;
      }
    }

    bool __fastcall cellScriptsHook(void* cell, void* /* edx */, int ignore3D, int ignoreActors) {
      cleanCellScripts(reinterpret_cast<uintptr_t>(cell));
      return reinterpret_cast<CellRunFn>(CellScriptsRun)(cell, ignore3D, ignoreActors);
    }
  }


  void vrNetCellScriptGuardInstall() {
    static bool done = false;

    if (done)
      return;

    done = true;
    HMODULE exe = GetModuleHandleA(nullptr);
    auto dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(exe);
    auto nt  = dos ? reinterpret_cast<const IMAGE_NT_HEADERS*>(reinterpret_cast<const uint8_t*>(exe) + dos->e_lfanew) : nullptr;

    if (!nt || dos->e_magic != IMAGE_DOS_SIGNATURE || nt->Signature != IMAGE_NT_SIGNATURE) {
      Logger::warn("VR: Net: the cells' script lists guard: the game's executable not read: not taken");
      return;
    }

    g_exeStart = reinterpret_cast<uintptr_t>(exe);
    g_exeEnd   = g_exeStart + nt->OptionalHeader.SizeOfImage;
    uint32_t taken = 0;
    std::string where;

    for (uintptr_t site = ScriptsPassStart; site + 5 <= ScriptsPassEnd; site++) {
      auto code = reinterpret_cast<uint8_t*>(site);

      if (*code != 0xE8 || site + 5 + *reinterpret_cast<int32_t*>(code + 1) != CellScriptsRun)
        continue;

      DWORD old = 0;

      if (!VirtualProtect(code + 1, 4, PAGE_EXECUTE_READWRITE, &old))
        continue;

      *reinterpret_cast<int32_t*>(code + 1) = int32_t(reinterpret_cast<uintptr_t>(&cellScriptsHook) - (site + 5));
      VirtualProtect(code + 1, 4, old, &old);
      FlushInstructionCache(GetCurrentProcess(), code, 5);
      taken++;
      where += str::format(" ", std::hex, site, std::dec);
      site += 4;
    }

    if (taken)
      Logger::info(str::format("VR: Net: the cells' script lists guard: ", taken, " call(s) to 0x54C740 taken (at", where,
        "); the game's executable ", std::hex, g_exeStart, "-", g_exeEnd, std::dec));
    else
      Logger::warn("VR: Net: the cells' script lists guard: no call to 0x54C740 found in the scripts pass (another mod's hook there?): not taken");
  }


  void vrNetMainMenuInstall() {
    static bool done = false;

    if (done)
      return;

    done = true;
    auto site = reinterpret_cast<uint8_t*>(MenuSetupCall);

    if (*site != 0xE8) {
      Logger::warn(str::format("VR: Net: Lobby: the start menu's option set-up call at ", std::hex, MenuSetupCall, std::dec, " is not a call: no Salas Online button"));
      return;
    }

    int32_t rel = *reinterpret_cast<int32_t*>(site + 1);
    g_setupOriginal = MenuSetupCall + 5 + rel;
    DWORD old = 0;

    if (!VirtualProtect(site + 1, 4, PAGE_EXECUTE_READWRITE, &old))
      return;

    *reinterpret_cast<int32_t*>(site + 1) = int32_t(reinterpret_cast<uintptr_t>(&menuSetupHook) - (MenuSetupCall + 5));
    VirtualProtect(site + 1, 4, old, &old);
    FlushInstructionCache(GetCurrentProcess(), site, 5);
    Logger::info(str::format("VR: Net: Lobby: the start menu's option set-up call taken (it went to ", std::hex, g_setupOriginal, std::dec, ")"));
  }

}
