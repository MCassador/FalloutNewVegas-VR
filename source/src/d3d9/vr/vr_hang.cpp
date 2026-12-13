#include <windows.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_net.h"

namespace dxvk {

  namespace {

    std::atomic<uint64_t> g_beat { 0 };
    std::atomic<bool>     g_started { false };
    std::atomic<bool>     g_loading { false };
    HANDLE                g_mainThread = nullptr;

    uint64_t nowMs() {
      return uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
    }

    std::string whereIs(uintptr_t address) {
      HMODULE module = nullptr;
      char name[MAX_PATH] = { };

      if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                              reinterpret_cast<LPCSTR>(address), &module) || !module)
        return str::format(std::hex, address);

      GetModuleFileNameA(module, name, sizeof(name));
      const char* file = name;

      for (const char* c = name; *c; c++) {
        if (*c == '\\' || *c == '/')
          file = c + 1;
      }

      return str::format(file, "+0x", std::hex, address - reinterpret_cast<uintptr_t>(module), " (", address, ")");
    }

    using DumpFn = BOOL (WINAPI*)(HANDLE, DWORD, HANDLE, int, void*, void*, void*);

    void dumpHang() {
      // Where the main thread stands and its stack's words, copied while it is held (10/11, the review: nothing that
      // takes a lock meanwhile, the logger's nor the loader's, it may hold them); told once it runs again
      static uintptr_t words[2048];
      uint32_t count = 0;
      uintptr_t ip = 0;
      bool read = false;

      if (g_mainThread && SuspendThread(g_mainThread) != DWORD(-1)) {
        CONTEXT context = { };
        context.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;

        if (GetThreadContext(g_mainThread, &context)) {
#ifdef _WIN64
          uintptr_t sp = context.Rsp;
          ip = context.Rip;
#else
          uintptr_t sp = context.Esp;
          ip = context.Eip;
#endif
          read = true;

          for (; count < 2048; count++) {
            SIZE_T got = 0;

            if (!ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(sp + count * sizeof(uintptr_t)), &words[count], sizeof(uintptr_t), &got))
              break;
          }
        }

        ResumeThread(g_mainThread);
      }

      if (read) {
        Logger::err("VR: Hang: the game's main loop has not come round for 20 s; its thread was at " + whereIs(ip) + ", its stack returns to:");
        uint32_t shown = 0;

        for (uint32_t k = 0; k < count && shown < 24; k++) {
          HMODULE module = nullptr;

          if (words[k] > 0x10000 && GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                                       reinterpret_cast<LPCSTR>(words[k]), &module) && module) {
            Logger::err(str::format("VR: Hang:   +0x", std::hex, k * sizeof(uintptr_t), std::dec, " ", whereIs(words[k])));
            shown++;
          }
        }
      }

      HMODULE help = LoadLibraryA("dbghelp.dll");
      auto dump = help ? reinterpret_cast<DumpFn>(GetProcAddress(help, "MiniDumpWriteDump")) : nullptr;

      if (!dump)
        return;

      SYSTEMTIME t;
      GetLocalTime(&t);
      char path[96];
      std::snprintf(path, sizeof(path), "FNVVR-travou-%04u%02u%02u-%02u%02u%02u.dmp", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
      HANDLE file = CreateFileA(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);

      if (file == INVALID_HANDLE_VALUE)
        return;

      // MiniDumpWithThreadInfo: every thread's stack and where each stands
      BOOL made = dump(GetCurrentProcess(), GetCurrentProcessId(), file, 0x1000, nullptr, nullptr, nullptr);
      CloseHandle(file);
      Logger::err(std::string("VR: Hang: ") + (made ? "the game's picture kept in " : "the game's picture could not be kept in ") + path);
    }

    void watch() {
      bool dumped = false;

      while (true) {
        std::this_thread::sleep_for(std::chrono::seconds(1));
        uint64_t beat = g_beat.load();

        if (!beat || g_loading.load())
          continue;

        uint64_t quiet = nowMs() - beat;

        if (quiet < 20000) {
          dumped = false;
          continue;
        }

        if (!dumped) {
          dumped = true;
          dumpHang();
        }
      }
    }

  }


  void vrHangBeat(bool loading) {
    g_loading.store(loading);

    if (!g_started.exchange(true)) {
      DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &g_mainThread,
        THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, 0);
      std::thread(watch).detach();
      Logger::info("VR: Hang: watched (20 s without the game's main loop: FNVVR-travou-*.dmp in the game's folder)");
    }

    g_beat.store(nowMs());
  }

}
