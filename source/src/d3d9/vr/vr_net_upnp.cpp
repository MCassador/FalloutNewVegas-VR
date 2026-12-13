// 11/11 (user: "how to create the host on each one's PC like his [MODWVR]"): who hosts the co-op asks his router (UPnP) to open the
// co-op's ports (New Vegas Co-op's, UDP and TCP, and ours, its + 1, UDP), so the friend joins by the host's public IP with no VPN
// (Radmin) and no hand port forwarding. Plain SSDP + SOAP over Winsock taken by hand (as vr_net's), on a thread of its own; every
// step logged ("VR: Net: UPnP: ...").
// 11/11 (the review M2: the ports were opened for ever, lease 0, and never closed, even after the game was gone): a lease of
// 2 hours, renewed every hour while this PC hosts; closed (DeletePortMapping) when it stops hosting and when the game
// quits. The thread writes the log through the game's thread only (vrNetThreadSay) and catches anything thrown.
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <windows.h>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_net.h"

namespace dxvk {

  namespace {

    using StartupFn  = int (__stdcall*)(uint16_t, void*);
    using SocketFn   = uintptr_t (__stdcall*)(int, int, int);
    using ConnectFn  = int (__stdcall*)(uintptr_t, const void*, int);
    using SendFn     = int (__stdcall*)(uintptr_t, const char*, int, int);
    using RecvFn     = int (__stdcall*)(uintptr_t, char*, int, int);
    using SendToFn   = int (__stdcall*)(uintptr_t, const char*, int, int, const void*, int);
    using RecvFromFn = int (__stdcall*)(uintptr_t, char*, int, int, void*, int*);
    using SetOptFn   = int (__stdcall*)(uintptr_t, int, int, const char*, int);
    using CloseFn    = int (__stdcall*)(uintptr_t);
    using NameFn     = int (__stdcall*)(uintptr_t, void*, int*);
    using AddrFn     = unsigned long (__stdcall*)(const char*);
    using ErrorFn    = int (__stdcall*)();

    constexpr uintptr_t NoSocket = ~uintptr_t(0);

    std::mutex  g_publicLock;
    std::string g_public;
    std::string g_publicSeen;

    struct Addr4 {
      uint16_t family;
      uint16_t port;     // network order
      uint32_t ip;       // network order
      uint8_t  zero[8];
    };

    struct Ws {
      SocketFn socket = nullptr; ConnectFn connect = nullptr; SendFn send = nullptr; RecvFn recv = nullptr;
      SendToFn sendto = nullptr; RecvFromFn recvfrom = nullptr; SetOptFn setopt = nullptr; CloseFn close = nullptr;
      NameFn sockname = nullptr; AddrFn addr = nullptr; ErrorFn error = nullptr;
    };

    uint16_t netOrder(uint16_t v) { return uint16_t((v >> 8) | (v << 8)); }

    std::string ipText(uint32_t ip) {
      const uint8_t* b = reinterpret_cast<const uint8_t*>(&ip);
      return str::format(uint32_t(b[0]), ".", uint32_t(b[1]), ".", uint32_t(b[2]), ".", uint32_t(b[3]));
    }

    bool load(Ws& ws) {
      HMODULE dll = LoadLibraryA("ws2_32.dll");

      if (!dll)
        return false;

      auto proc = [dll](const char* name) { return reinterpret_cast<void*>(GetProcAddress(dll, name)); };
      auto startup = reinterpret_cast<StartupFn>(proc("WSAStartup"));
      ws.socket   = reinterpret_cast<SocketFn>(proc("socket"));
      ws.connect  = reinterpret_cast<ConnectFn>(proc("connect"));
      ws.send     = reinterpret_cast<SendFn>(proc("send"));
      ws.recv     = reinterpret_cast<RecvFn>(proc("recv"));
      ws.sendto   = reinterpret_cast<SendToFn>(proc("sendto"));
      ws.recvfrom = reinterpret_cast<RecvFromFn>(proc("recvfrom"));
      ws.setopt   = reinterpret_cast<SetOptFn>(proc("setsockopt"));
      ws.close    = reinterpret_cast<CloseFn>(proc("closesocket"));
      ws.sockname = reinterpret_cast<NameFn>(proc("getsockname"));
      ws.addr     = reinterpret_cast<AddrFn>(proc("inet_addr"));
      ws.error    = reinterpret_cast<ErrorFn>(proc("WSAGetLastError"));

      if (!startup || !ws.socket || !ws.connect || !ws.send || !ws.recv || !ws.sendto || !ws.recvfrom || !ws.setopt
       || !ws.close || !ws.sockname || !ws.addr || !ws.error)
        return false;

      static char data[512];
      return startup(0x0202, data) == 0;
    }

    void timeouts(const Ws& ws, uintptr_t s, DWORD ms) {
      ws.setopt(s, 0xFFFF, 0x1006, reinterpret_cast<const char*>(&ms), sizeof(ms));  // SO_RCVTIMEO
      ws.setopt(s, 0xFFFF, 0x1005, reinterpret_cast<const char*>(&ms), sizeof(ms));  // SO_SNDTIMEO
    }

    std::string lower(std::string text) {
      for (char& c : text)
        c = char(tolower(uint8_t(c)));
      return text;
    }

    struct Url {
      uint32_t    ip = 0;
      uint16_t    port = 80;
      std::string host;
      std::string path = "/";
    };

    // http://192.168.0.1:5000/rootDesc.xml (routers give their numbers, not names)
    bool parseUrl(const Ws& ws, const std::string& text, Url& url) {
      size_t at = text.find("://");

      if (at == std::string::npos)
        return false;

      size_t start = at + 3;
      size_t slash = text.find('/', start);
      std::string hostPort = text.substr(start, slash == std::string::npos ? std::string::npos : slash - start);
      url.path = slash == std::string::npos ? "/" : text.substr(slash);
      url.host = hostPort;
      size_t colon = hostPort.find(':');
      std::string host = colon == std::string::npos ? hostPort : hostPort.substr(0, colon);
      int port = colon == std::string::npos ? 80 : std::atoi(hostPort.c_str() + colon + 1);
      url.port = port > 0 && port < 65536 ? uint16_t(port) : 80;
      unsigned long ip = ws.addr(host.c_str());

      if (ip == 0xFFFFFFFFul || ip == 0)
        return false;

      url.ip = uint32_t(ip);
      return true;
    }

    // One HTTP exchange (Connection: close): the whole answer, and our own address on that link (the router's side of the LAN)
    bool http(const Ws& ws, const Url& url, const std::string& request, std::string& answer, uint32_t* ownIp) {
      uintptr_t s = ws.socket(2, 1, 6);

      if (s == NoSocket)
        return false;

      timeouts(ws, s, 4000);
      Addr4 to = { 2, netOrder(url.port), url.ip, { } };

      if (ws.connect(s, &to, sizeof(to)) != 0) {
        vrNetThreadSay(true, str::format("VR: Net: UPnP: could not reach the router at ", ipText(url.ip), ":", url.port, " (error ", ws.error(), ")"));
        ws.close(s);
        return false;
      }

      if (ownIp) {
        Addr4 own = { };
        int size = sizeof(own);

        if (ws.sockname(s, &own, &size) == 0)
          *ownIp = own.ip;
      }

      size_t sent = 0;

      while (sent < request.size()) {
        int n = ws.send(s, request.data() + sent, int(request.size() - sent), 0);

        if (n <= 0)
          break;

        sent += size_t(n);
      }

      answer.clear();
      char buffer[4096];

      while (answer.size() < 256 * 1024) {
        int n = ws.recv(s, buffer, sizeof(buffer), 0);

        if (n <= 0)
          break;

        answer.append(buffer, size_t(n));
      }

      ws.close(s);
      return !answer.empty();
    }

    std::string between(const std::string& text, const std::string& open, const std::string& close, size_t from = 0) {
      size_t a = text.find(open, from);

      if (a == std::string::npos)
        return { };

      a += open.size();
      size_t b = text.find(close, a);
      return b == std::string::npos ? std::string() : text.substr(a, b - a);
    }

    struct Gateway {
      Url         control;
      std::string service;
      uint32_t    ownIp = 0;
    };

    // The router's description: its WANIPConnection (or WANPPPConnection) service and where to send it orders
    bool readGateway(const Ws& ws, const Url& where, Gateway& gateway) {
      std::string answer;
      std::string request = "GET " + where.path + " HTTP/1.1\r\nHost: " + where.host + "\r\nConnection: close\r\n\r\n";

      if (!http(ws, where, request, answer, &gateway.ownIp))
        return false;

      for (const char* kind : { "WANIPConnection", "WANPPPConnection" }) {
        size_t at = 0;

        while ((at = answer.find("<service>", at)) != std::string::npos) {
          size_t end = answer.find("</service>", at);
          std::string block = answer.substr(at, end == std::string::npos ? std::string::npos : end - at);
          at += 9;
          std::string type = between(block, "<serviceType>", "</serviceType>");

          if (type.find(kind) == std::string::npos)
            continue;

          std::string control = between(block, "<controlURL>", "</controlURL>");

          if (control.empty())
            continue;

          gateway.control = where;

          if (control.find("://") != std::string::npos) {
            if (!parseUrl(ws, control, gateway.control))
              continue;
          } else {
            gateway.control.path = control[0] == '/' ? control : "/" + control;
          }

          gateway.service = type;
          return true;
        }
      }

      vrNetThreadSay(true, str::format("VR: Net: UPnP: the router's description (", answer.size(), " bytes) has no WANIPConnection/WANPPPConnection"));
      return false;
    }

    bool soap(const Ws& ws, const Gateway& gateway, const std::string& action, const std::string& args, std::string& answer) {
      std::string body = "<?xml version=\"1.0\"?>\r\n<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
        "s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\"><s:Body><u:" + action + " xmlns:u=\"" + gateway.service + "\">"
        + args + "</u:" + action + "></s:Body></s:Envelope>\r\n";
      std::string request = "POST " + gateway.control.path + " HTTP/1.1\r\nHost: " + gateway.control.host
        + "\r\nContent-Type: text/xml; charset=\"utf-8\"\r\nSOAPAction: \"" + gateway.service + "#" + action + "\"\r\nContent-Length: "
        + std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n" + body;

      if (!http(ws, gateway.control, request, answer, nullptr))
        return false;

      return answer.compare(0, 12, "HTTP/1.1 200") == 0 || answer.compare(0, 12, "HTTP/1.0 200") == 0;
    }

    bool openPort(const Ws& ws, const Gateway& gateway, uint16_t port, const char* protocol, bool tell) {
      std::string answer;
      std::string error;

      // 11/11 (the review M2): 2 hours, renewed while hosting; a router that takes only permanent ones (725) gets 0, which
      // is closed by us when hosting ends or the game quits
      for (const char* lease : { "7200", "0" }) {
        if (lease[0] == '0' && error != "725")
          break;

        std::string args = "<NewRemoteHost></NewRemoteHost><NewExternalPort>" + std::to_string(port) + "</NewExternalPort><NewProtocol>"
          + protocol + "</NewProtocol><NewInternalPort>" + std::to_string(port) + "</NewInternalPort><NewInternalClient>" + ipText(gateway.ownIp)
          + "</NewInternalClient><NewEnabled>1</NewEnabled><NewPortMappingDescription>FNVVR co-op " + std::to_string(port)
          + "</NewPortMappingDescription><NewLeaseDuration>" + lease + "</NewLeaseDuration>";

        if (soap(ws, gateway, "AddPortMapping", args, answer)) {
          if (tell)
            vrNetThreadSay(false, str::format("VR: Net: UPnP: port ", port, " ", protocol, " opened on the router to this PC (", ipText(gateway.ownIp),
              ", lease ", lease[0] == '0' ? "permanent: the router takes no other; closed by us" : "2 h, renewed while hosting", ")"));
          return true;
        }

        error = between(answer, "<errorCode>", "</errorCode>");
      }

      std::string text  = between(answer, "<errorDescription>", "</errorDescription>");
      vrNetThreadSay(true, str::format("VR: Net: UPnP: the router refused port ", port, " ", protocol, " (", error.empty() ? answer.substr(0, 40) : error,
        " ", text, ")"));
      return false;
    }

    bool closePort(const Ws& ws, const Gateway& gateway, uint16_t port, const char* protocol) {
      std::string answer;
      std::string args = "<NewRemoteHost></NewRemoteHost><NewExternalPort>" + std::to_string(port) + "</NewExternalPort><NewProtocol>"
        + protocol + "</NewProtocol>";
      bool done = soap(ws, gateway, "DeletePortMapping", args, answer);
      vrNetThreadSay(false, str::format("VR: Net: UPnP: port ", port, " ", protocol, done ? " closed on the router" : " not closed by the router (",
        done ? std::string() : between(answer, "<errorCode>", "</errorCode>") + ")"));
      return done;
    }

    // B4 (the review): a network the internet cannot come in by (10/8, 172.16/12, 192.168/16, the carriers' 100.64/10)
    bool insideAddress(const Ws& ws, const std::string& text) {
      unsigned long ip = ws.addr(text.c_str());

      if (ip == 0xFFFFFFFFul || ip == 0)
        return false;

      uint8_t a = uint8_t(ip & 0xFF), b = uint8_t((ip >> 8) & 0xFF);
      return a == 10 || (a == 172 && b >= 16 && b < 32) || (a == 192 && b == 168) || (a == 100 && b >= 64 && b < 128);
    }

    // 1. Who is the router: SSDP asks the LAN's gateways (both versions of the device); 2. its control point
    bool findGateway(const Ws& ws, uint16_t coopPort, Gateway& found) {
      uintptr_t s = ws.socket(2, 2, 17);

      if (s == NoSocket) {
        vrNetThreadSay(true, "VR: Net: UPnP: no socket");
        return false;
      }

      timeouts(ws, s, 1500);
      Addr4 group = { 2, netOrder(1900), uint32_t(ws.addr("239.255.255.250")), { } };

      for (const char* kind : { "urn:schemas-upnp-org:device:InternetGatewayDevice:1", "urn:schemas-upnp-org:device:InternetGatewayDevice:2",
                                "urn:schemas-upnp-org:service:WANIPConnection:1" }) {
        std::string search = std::string("M-SEARCH * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\nMAN: \"ssdp:discover\"\r\nMX: 2\r\nST: ") + kind + "\r\n\r\n";
        ws.sendto(s, search.data(), int(search.size()), 0, &group, sizeof(group));
      }

      std::vector<std::string> places;
      DWORD until = GetTickCount() + 3500;

      while (int(until - GetTickCount()) > 0 && places.size() < 8 && !vrNetGameQuitting()) {
        char buffer[2048];
        Addr4 from = { };
        int size = sizeof(from);
        int n = ws.recvfrom(s, buffer, sizeof(buffer) - 1, 0, &from, &size);

        if (n <= 0) {
          // 11/11 (the review B2): the wait over is 10060; anything else not spun on
          if (ws.error() != 10060)
            Sleep(10);

          continue;
        }

        std::string reply(buffer, size_t(n));
        std::string low = lower(reply);
        size_t at = low.find("\nlocation:");

        if (at == std::string::npos)
          continue;

        at += 10;
        size_t end = reply.find('\r', at);
        std::string place = reply.substr(at, end == std::string::npos ? std::string::npos : end - at);
        place.erase(0, place.find_first_not_of(" \t"));

        bool seen = false;
        for (const std::string& p : places)
          seen |= p == place;

        if (!seen) {
          places.push_back(place);
          vrNetThreadSay(false, str::format("VR: Net: UPnP: a gateway answered from ", ipText(from.ip), ": ", place));
        }
      }

      ws.close(s);

      if (places.empty()) {
        vrNetThreadSay(true, "VR: Net: UPnP: no router answered (UPnP off in the router, or another network): the friend still needs Radmin VPN or the ports "
          + std::to_string(coopPort) + " and " + std::to_string(coopPort + 1) + " opened by hand");
        return false;
      }

      for (const std::string& place : places) {
        Url where;
        Gateway gateway;

        if (!parseUrl(ws, place, where) || !readGateway(ws, where, gateway) || !gateway.ownIp)
          continue;

        vrNetThreadSay(false, str::format("VR: Net: UPnP: router service ", gateway.service, " at ", ipText(gateway.control.ip), ":", gateway.control.port,
          gateway.control.path, ", this PC on the LAN = ", ipText(gateway.ownIp)));
        found = gateway;
        return true;
      }

      vrNetThreadSay(true, "VR: Net: UPnP: the router answered but its control point could not be used: ports not opened");
      return false;
    }

    // 3. The ports (\p first: said in the log and the text file; a renewal quietly)
    bool openAll(const Ws& ws, const Gateway& gateway, uint16_t coopPort, bool first) {
      bool ok = openPort(ws, gateway, coopPort, "UDP", first);
      openPort(ws, gateway, coopPort, "TCP", first);
      ok &= openPort(ws, gateway, uint16_t(coopPort + 1), "UDP", first);
      openPort(ws, gateway, 27962, "UDP", first);   // the room list's (vr_net_lobby.cpp)

      if (!first)
        return ok;

      std::string answer;
      std::string outside;

      if (soap(ws, gateway, "GetExternalIPAddress", "", answer))
        outside = between(answer, "<NewExternalIPAddress>", "</NewExternalIPAddress>");

      {
        std::lock_guard<std::mutex> lock(g_publicLock);
        g_public = outside;
      }

      vrNetThreadSay(false, str::format("VR: Net: UPnP: ", ok ? "done" : "not all opened", "; this PC's public address = ",
        outside.empty() ? "(the router did not say)" : outside, ": the friend puts it in NVCoop.ini JoinAddress"));

      // For the user to send the friend: a text next to the game
      if (!outside.empty()) {
        if (FILE* f = std::fopen("FNVVR-meu-IP.txt", "w")) {
          std::fprintf(f, "IP para o amigo entrar (NVCoop.ini, JoinAddress): %s\nPortas abertas no roteador: %u (UDP/TCP) e %u (UDP)%s\n",
            outside.c_str(), uint32_t(coopPort), uint32_t(coopPort + 1), ok ? "" : " - nem todas abriram, ver o log");

          if (insideAddress(ws, outside))
            std::fprintf(f, "ATENCAO: o roteador recebe um IP de rede interna da operadora (CGNAT): pela internet o amigo nao chega; use o Radmin VPN.\n");

          std::fclose(f);
        }
      }

      return ok;
    }

    void closeAll(const Ws& ws, const Gateway& gateway, uint16_t coopPort) {
      closePort(ws, gateway, coopPort, "UDP");
      closePort(ws, gateway, coopPort, "TCP");
      closePort(ws, gateway, uint16_t(coopPort + 1), "UDP");
      closePort(ws, gateway, 27962, "UDP");
    }

    std::atomic<bool>     g_upnpWanted { false };
    std::atomic<uint16_t> g_upnpPort { 0 };
    std::atomic<bool>     g_upnpStarted { false };

    // 11/11 (the review M2): opened while this PC hosts, renewed every hour (lease 2 h), closed when it stops or the game quits
    void upnpRunBody() {
      Ws ws;

      if (!load(ws)) {
        vrNetThreadSay(true, "VR: Net: UPnP: Winsock not loaded");
        return;
      }

      Gateway gateway;
      bool haveGateway = false, open = false;
      uint16_t openPortNumber = 0;
      DWORD renewAt = 0, retryAt = 0;

      for (;;) {
        bool quitting = vrNetGameQuitting();
        bool wanted = g_upnpWanted && !quitting;
        uint16_t port = g_upnpPort;
        DWORD now = GetTickCount();

        if (open && (!wanted || port != openPortNumber)) {
          // Nothing written when quitting (vrNetThreadSay is quiet then): closed all the same
          closeAll(ws, gateway, openPortNumber);
          open = false;
        }

        if (quitting)
          return;

        if (wanted && port && (!open || int(now - renewAt) >= 0) && int(now - retryAt) >= 0) {
          if (!haveGateway)
            haveGateway = findGateway(ws, port, gateway);

          bool first = !open;

          if (haveGateway) {
            // Whatever opened is closed later; what the router refused is asked again in 10 minutes
            bool ok = openAll(ws, gateway, port, first);
            open = true;
            openPortNumber = port;
            renewAt = GetTickCount() + (ok ? 60 : 10) * 60 * 1000;

            if (!first)
              vrNetThreadSay(false, ok ? "VR: Net: UPnP: the router's ports renewed (2 h more)" : "VR: Net: UPnP: a renewal refused: asked again in 10 minutes");
          } else {
            // No router: looked for again in 10 minutes
            retryAt = GetTickCount() + 10 * 60 * 1000;
          }
        }

        Sleep(250);
      }
    }

    void upnpRun() {
      try {
        upnpRunBody();
      } catch (const std::exception& e) {
        vrNetThreadSay(true, str::format("VR: Net: UPnP: an error in its thread (", e.what(), "): the router left as it is"));
      } catch (...) {
        vrNetThreadSay(true, "VR: Net: UPnP: an unknown error in its thread: the router left as it is");
      }

      g_upnpStarted = false;
    }

  }


  std::string vrNetPublicAddress() {
    std::lock_guard<std::mutex> lock(g_publicLock);
    return g_public.empty() ? g_publicSeen : g_public;
  }


  void vrNetNotePublicSeen(const std::string& address) {
    std::lock_guard<std::mutex> lock(g_publicLock);

    if (address == g_publicSeen)
      return;

    // 11/11 (the review M1): heard on the room list's thread: written by the game's
    if (g_publicSeen.empty())
      vrNetThreadSay(false, "VR: Net: our public address as the DHT nodes see it: " + address);

    g_publicSeen = address;
  }


  void vrNetUpnpOpen(uint16_t coopPort) {
    if (!coopPort)
      return;

    g_upnpPort = coopPort;

    if (!g_upnpWanted.exchange(true))
      Logger::info(str::format("VR: Net: UPnP: this PC hosts: asking the router to open ", coopPort, " and ", coopPort + 1, " (2 h, renewed while hosting)"));

    if (!g_upnpStarted.exchange(true))
      std::thread(upnpRun).detach();
  }


  void vrNetUpnpClose() {
    if (g_upnpWanted.exchange(false))
      Logger::info("VR: Net: UPnP: this PC no longer hosts: the router's ports to be closed");
  }

}
