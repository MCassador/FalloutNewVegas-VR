#include <windows.h>

#include <algorithm>
#include <atomic>   // 05/12 round 6
#include <cstdint>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>   // 05/12 round 7
#include <set>     // 05/12 round 7
#include <string>
#include <vector>

#include "../../util/log/log.h"
#include "../../util/util_string.h"
#include "vr_stats.h"   // 05/12 (perf-0512 round 2)

#include "vr_audio_device.h"
#include "vr_game_file.h"
#include "vr_game_memory.h"

namespace dxvk {

  namespace {

    // The game's audio object, made once at its start (0x00AEA230 is its SetWindow)
    constexpr uintptr_t AudioObject       = 0x011F7080;
    constexpr uintptr_t AudioVtable       = 0x010A39D8;
    constexpr uintptr_t AudioListener     = 0x10;
    constexpr uintptr_t AudioDevice       = 0x38;
    constexpr uintptr_t AudioPrimary      = 0x3C;
    constexpr uintptr_t AudioWindow       = 0xA0;
    // Its listener object: the DirectSound listener it drives
    constexpr uintptr_t ListenerInterface = 0x48;
    // IID_IDirectSound3DListener, in the game's data
    constexpr uintptr_t ListenerIid       = 0x01100FA4;

    // What SetWindow asks for: DSSCL_PRIORITY; a primary buffer with volume and 3D
    constexpr DWORD CooperativeLevel = 2;
    constexpr DWORD PrimaryFlags     = 0x91;

    // A sound copied from one already loaded (the game's cache of sounds) took that one's device, gone with it (0x00AF0630):
    // mov eax, [edx+0x198] made mov eax, [the audio object's device]
    constexpr uintptr_t CopyDeviceSite = 0x00AF074A;
    constexpr uint8_t   CopyDeviceOld[6] = { 0x8B, 0x82, 0x98, 0x01, 0x00, 0x00 };
    constexpr uint8_t   CopyDeviceNew[6] = { 0xA1, 0xB8, 0x70, 0x1F, 0x01, 0x90 };
    static_assert(AudioObject + AudioDevice == 0x011F70B8);

    // Seconds the default device has to stay the same before moving to it (it may come and go while connecting)
    constexpr ULONGLONG SettleMs = 1500;
    constexpr uint32_t  LogMax   = 30;

#pragma pack(push, 1)
    struct WaveFormat {
      uint16_t tag;
      uint16_t channels;
      uint32_t rate;
      uint32_t average;
      uint16_t align;
      uint16_t bits;
      uint16_t extra;
    };
#pragma pack(pop)

    struct BufferDesc {
      DWORD             size;
      DWORD             flags;
      DWORD             bytes;
      DWORD             reserved;
      const WaveFormat* format;
      uint8_t           algorithm[16];
    };

    using QueryFn         = HRESULT (__stdcall*)(void* self, const void* iid, void** out);
    using ReleaseFn       = ULONG   (__stdcall*)(void* self);
    using CreateBufferFn  = HRESULT (__stdcall*)(void* self, const BufferDesc* desc, void** out, void* outer);
    using CooperativeFn   = HRESULT (__stdcall*)(void* self, HWND window, DWORD level);
    using DefaultDeviceFn = HRESULT (__stdcall*)(void* self, int flow, int role, void** device);
    using DeviceIdFn      = HRESULT (__stdcall*)(void* self, wchar_t** id);

    using DirectSoundCreateFn = HRESULT (__stdcall*)(const void* device, void** out, void* outer);
    using CoInitializeFn      = HRESULT (__stdcall*)(void* reserved, DWORD flags);
    using CoCreateFn          = HRESULT (__stdcall*)(const GUID& clsid, void* outer, DWORD context, const GUID& iid, void** out);
    using CoFreeFn            = void    (__stdcall*)(void* memory);

    // Slots of the COM tables used here
    constexpr uint32_t SlotQuery        = 0;
    constexpr uint32_t SlotRelease      = 2;
    constexpr uint32_t SlotCreateBuffer = 3;
    constexpr uint32_t SlotCooperative  = 6;
    constexpr uint32_t SlotDefaultDevice = 4;
    constexpr uint32_t SlotDeviceId     = 5;

    const GUID ClsidEnumerator = { 0xBCDE0395, 0xE52F, 0x467C, { 0x8E, 0x3D, 0xC4, 0x57, 0x92, 0x91, 0x69, 0x2E } };
    const GUID IidEnumerator   = { 0xA95664D2, 0x9614, 0x4F35, { 0xA7, 0x46, 0xDE, 0x8D, 0xB6, 0x36, 0x17, 0xE6 } };

    template<typename Fn>
    Fn method(void* object, uint32_t slot) {
      return reinterpret_cast<Fn>((*reinterpret_cast<void***>(object))[slot]);
    }

    uint8_t* audio() {
      return reinterpret_cast<uint8_t*>(AudioObject);
    }

    template<typename T>
    T& field(uint8_t* object, uintptr_t offset) {
      return *reinterpret_cast<T*>(object + offset);
    }

    uint32_t g_logs = 0;

    // A sound buffer's table: GetStatus, Lock, Play, SetVolume, SetFrequency, Stop, Unlock, Restore
    constexpr uint32_t SlotStatus    = 9;
    constexpr uint32_t SlotLock      = 11;
    constexpr uint32_t SlotPlay      = 12;
    constexpr uint32_t SlotVolume    = 15;
    constexpr uint32_t SlotFrequency = 17;
    constexpr uint32_t SlotStop      = 18;
    constexpr uint32_t SlotUnlock    = 19;
    constexpr uint32_t SlotRestore   = 20;
    using StatusFn    = HRESULT (__stdcall*)(void* self, DWORD* status);
    using LockFn      = HRESULT (__stdcall*)(void* self, DWORD offset, DWORD bytes, void** one, DWORD* oneBytes, void** two, DWORD* twoBytes, DWORD flags);
    using UnlockFn    = HRESULT (__stdcall*)(void* self, void* one, DWORD oneBytes, void* two, DWORD twoBytes);
    using PlayFn      = HRESULT (__stdcall*)(void* self, DWORD reserved, DWORD priority, DWORD flags);
    using VolumeFn    = HRESULT (__stdcall*)(void* self, LONG volume);
    using FrequencyFn = HRESULT (__stdcall*)(void* self, DWORD frequency);
    using StopFn      = HRESULT (__stdcall*)(void* self);
    using RestoreFn   = HRESULT (__stdcall*)(void* self);
    // 05/12 B2: SetCurrentPosition, for a sound played once from its start (vrAudioOnce)
    constexpr uint32_t SlotPosition = 13;
    using PositionFn  = HRESULT (__stdcall*)(void* self, DWORD position);
    bool g_once = false;
    // 06/12 (vrAudioOncePanned, the gun rattle): SetPan, the voice made with DSBCAPS_CTRLPAN
    constexpr uint32_t SlotPan = 16;
    using PanFn = HRESULT (__stdcall*)(void* self, LONG pan);
    bool g_panned = false;
    LONG g_panValue = 0;

    // With volume and frequency, heard when the window has not the focus (a VR game's seldom has)
    constexpr DWORD LoopFlags = 0x20 | 0x80 | 0x8000 | 0x10000;
    constexpr uint32_t VrLoops = 40;   // 11/11: 5 for the called Vertibird's blades; 05/12 B2: 6-23 the personal helicopters' weapons; 05/12 jet B: 21-24 the engines, 25-27 transitions / flares, 32-34 the jet's lock and switch
    // The game's own files, as its form of sound files: archives of sounds
    constexpr uint32_t ArchiveSounds = 0x8;

    struct Loop {
      bool                 read    = false;
      bool                 usable  = false;
      std::vector<uint8_t> pcm;
      WaveFormat           format  = { };
      void*                buffer  = nullptr;
      void*                device  = nullptr;
      bool                 playing = false;
      LONG                 volume  = 1;
      DWORD                rate    = 0;
      std::string          path;   // 05/12 jet B: the file it holds (another file asked on the same voice: read again)
    };

    Loop g_loops[VrLoops];
    bool g_loopPanCap[VrLoops] = { };   // 06/12: the voice's buffer made with the pan control
    double g_lastReadMs = 0.0;   // 05/12 (perf-0512 round 2)

    // 05/12 night (perf-0512, d3d9.vrAudioWaveCache): the decoded files by path, at most 48 MB
    struct KeptWave { WaveFormat format = { }; std::vector<uint8_t> pcm; };
    bool g_waveCacheOn = true;
    std::map<std::string, std::unique_ptr<KeptWave>> g_waves;
    size_t g_waveBytes = 0;
    bool   g_lastFromMemory = false;
    constexpr size_t WaveCacheMost = 48u << 20;

    bool readWaveFile(Loop& loop, const char* path);

    // 05/12 round 6 (perf-0512): the low-memory guard lets the cache go (vrAudioWaveCacheDrop), done here at the next read (this thread's)
    std::atomic<bool> g_waveDropAsked { false };

    // 05/12 round 7 (perf-0512; 052225: the jet's first frame read three engine WAVs 9.6 + 8.6 + 10.4 ms, weapon WAVs 4-7 ms at their first
    // shot, the parachute's wind 9.2 ms, all on the game's thread): a looping voice's loose file read and decoded by a worker (Win32 reads:
    // MO2's virtual folder answers any thread); the voice starts when its file is in; a file not loose (in an archive) and the one-shot
    // sounds are read as before (d3d9.vrAudioReadAsync). vrAudioPreload asks for a file ahead. Over 48 MB the least recently used let go
    struct AsyncWave { WaveFormat format = { }; std::vector<uint8_t> pcm; };
    bool     g_asyncOn = true;
    std::mutex g_asyncLock;
    HANDLE   g_asyncWake = nullptr;
    std::vector<std::string> g_asyncQueue;
    std::set<std::string>    g_asyncAsked;      // queued or being read
    std::map<std::string, std::unique_ptr<AsyncWave>> g_asyncDone;
    std::set<std::string>    g_asyncNotLoose;
    std::string g_gameDir;
    double   g_asyncMs = 0.0;
    uint32_t g_asyncFiles = 0, g_asyncLogs = 0;
    bool     g_lastPending = false;
    std::map<std::string, uint64_t> g_waveUse;  // the kept files' last use (a counter)
    uint64_t g_waveTick = 0;
    uint32_t g_waveEvicted = 0;

    bool parseWave(const std::vector<uint8_t>& data, WaveFormat& format, std::vector<uint8_t>& pcm) {
      if (data.size() < 44 || std::memcmp(data.data(), "RIFF", 4) || std::memcmp(data.data() + 8, "WAVE", 4))
        return false;

      size_t at = 12;
      bool hasFormat = false;

      while (at + 8 <= data.size()) {
        uint32_t size = 0;
        std::memcpy(&size, data.data() + at + 4, 4);
        const uint8_t* body = data.data() + at + 8;

        if (!std::memcmp(data.data() + at, "fmt ", 4) && size >= 16 && at + 8 + size <= data.size()) {
          std::memcpy(&format, body, 16);
          format.extra = 0;
          hasFormat = true;
        } else if (!std::memcmp(data.data() + at, "data", 4)) {
          size_t bytes = std::min<size_t>(size, data.size() - at - 8);
          pcm.assign(body, body + bytes);
        }

        at += 8 + size_t(size) + (size & 1);
      }

      return hasFormat && !pcm.empty() && format.tag == 1;
    }

    bool readLoose(const std::string& path, std::vector<uint8_t>& data) {
      std::string full = g_gameDir + path;
      HANDLE h = CreateFileA(full.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);

      if (h == INVALID_HANDLE_VALUE)
        return false;

      LARGE_INTEGER size = { };
      bool ok = GetFileSizeEx(h, &size) && size.QuadPart > 44 && size.QuadPart < (64ll << 20);

      if (ok) {
        data.resize(size_t(size.QuadPart));
        DWORD got = 0;
        ok = ReadFile(h, data.data(), DWORD(data.size()), &got, nullptr) && got == data.size();
      }

      CloseHandle(h);
      return ok;
    }

    DWORD WINAPI asyncWorker(void*) {
      for (;;) {
        WaitForSingleObject(g_asyncWake, INFINITE);

        for (;;) {
          std::string path;
          {
            std::lock_guard<std::mutex> lock(g_asyncLock);

            if (g_asyncQueue.empty())
              break;

            path = g_asyncQueue.front();
            g_asyncQueue.erase(g_asyncQueue.begin());
          }

          LARGE_INTEGER from, to, freq;
          QueryPerformanceCounter(&from);
          std::vector<uint8_t> data;
          auto wave = std::make_unique<AsyncWave>();
          bool ok = readLoose(path, data) && parseWave(data, wave->format, wave->pcm);
          QueryPerformanceCounter(&to);
          QueryPerformanceFrequency(&freq);
          double ms = double(to.QuadPart - from.QuadPart) * 1000.0 / double(freq.QuadPart);

          std::lock_guard<std::mutex> lock(g_asyncLock);
          g_asyncAsked.erase(path);
          g_asyncMs += ms;
          g_asyncFiles++;

          if (ok && g_asyncOn)
            g_asyncDone[path] = std::move(wave);
          else
            g_asyncNotLoose.insert(path);
        }
      }
    }

    // true: the file is asked to the worker (or already); false: read it on this thread
    bool asyncAsk(const std::string& path) {
      if (!g_asyncOn || !g_waveCacheOn || path.empty())
        return false;

      std::lock_guard<std::mutex> lock(g_asyncLock);

      if (g_asyncNotLoose.count(path))
        return false;

      if (!g_asyncWake) {
        char exe[MAX_PATH] = { };
        GetModuleFileNameA(nullptr, exe, MAX_PATH);
        g_gameDir = exe;
        g_gameDir = g_gameDir.substr(0, g_gameDir.find_last_of("\\/") + 1);
        g_asyncWake = CreateEventA(nullptr, FALSE, FALSE, nullptr);
        HANDLE thread = g_asyncWake ? CreateThread(nullptr, 0, &asyncWorker, nullptr, 0, nullptr) : nullptr;

        if (!thread) {
          g_asyncOn = false;
          Logger::warn("VR: Audio: the sound reading worker did not start: files read on the game's thread as before");
          return false;
        }

        SetThreadPriority(thread, THREAD_PRIORITY_BELOW_NORMAL);
        CloseHandle(thread);
        Logger::info("VR: Audio: the sound reading worker started (d3d9.vrAudioReadAsync): loose WAVs read and decoded off the game's thread");
      }

      if (!g_asyncAsked.count(path)) {
        g_asyncAsked.insert(path);
        g_asyncQueue.push_back(path);
        SetEvent(g_asyncWake);
      }

      return true;
    }

    // a file into the kept ones; over 48 MB the least recently used let go first (never the one just kept)
    void keepWave(const std::string& path, const WaveFormat& format, const std::vector<uint8_t>& pcm) {
      if (!g_waveCacheOn || pcm.size() > WaveCacheMost || g_waves.count(path))
        return;

      while (g_waveBytes + pcm.size() > WaveCacheMost && !g_waves.empty()) {
        auto oldest = g_waves.begin();

        for (auto it = g_waves.begin(); it != g_waves.end(); ++it) {
          if (g_waveUse[it->first] < g_waveUse[oldest->first])
            oldest = it;
        }

        g_waveBytes -= oldest->second->pcm.size();
        g_waveUse.erase(oldest->first);
        g_waves.erase(oldest);
        g_waveEvicted++;
      }

      auto kept = std::make_unique<KeptWave>();
      kept->format = format;
      kept->pcm    = pcm;
      g_waveBytes += kept->pcm.size();
      g_waves[path] = std::move(kept);
      g_waveUse[path] = ++g_waveTick;

      if (g_waves.size() == 1 || g_waves.size() % 25 == 0)
        Logger::info(str::format("VR: Audio: ", g_waves.size(), " sound files kept in memory, ", double(g_waveBytes) / (1024.0 * 1024.0),
          " MB of the 32-bit address space (d3d9.vrAudioWaveCache; at most 48 MB, the least recently used let go: ", g_waveEvicted, " so far); the worker read ",
          g_asyncFiles, " files in ", g_asyncMs, " ms off the game's thread"));
    }

    bool readWave(Loop& loop, const char* path) {
      g_lastFromMemory = false;
      g_lastPending = false;

      if (g_waveDropAsked.exchange(false)) {
        Logger::info(str::format("VR: Audio: the sound files kept in memory let go (", g_waves.size(), " files, ", double(g_waveBytes) / (1024.0 * 1024.0),
          " MB): the 32-bit space is low; not kept again this session"));
        g_waves.clear();
        g_waveUse.clear();
        g_waveBytes = 0;
        g_waveCacheOn = false;
        std::lock_guard<std::mutex> lock(g_asyncLock);
        g_asyncOn = false;
        g_asyncDone.clear();
      }

      // the worker's finished files into the kept ones
      if (g_asyncWake) {
        std::map<std::string, std::unique_ptr<AsyncWave>> done;
        {
          std::lock_guard<std::mutex> lock(g_asyncLock);
          done.swap(g_asyncDone);
        }

        for (auto& entry : done)
          keepWave(entry.first, entry.second->format, entry.second->pcm);
      }

      if (g_waveCacheOn && path) {
        auto found = g_waves.find(path);

        if (found != g_waves.end()) {
          loop.format = found->second->format;
          loop.pcm    = found->second->pcm;
          g_waveUse[found->first] = ++g_waveTick;
          g_lastFromMemory = true;
          return true;
        }
      }

      // a looping voice: its file read by the worker, the voice asked again next frame (a one-shot sound is read here: it plays now)
      if (path && !g_once && asyncAsk(path)) {
        g_lastPending = true;
        return false;
      }

      if (!readWaveFile(loop, path))
        return false;

      if (g_waveCacheOn && path)
        keepWave(path, loop.format, loop.pcm);

      return true;
    }

    bool readWaveFile(Loop& loop, const char* path) {
      std::vector<uint8_t> data;

      if (!VrGameFile::read(path, ArchiveSounds, data) || data.size() < 44 || std::memcmp(data.data(), "RIFF", 4) || std::memcmp(data.data() + 8, "WAVE", 4)) {
        Logger::warn(str::format("VR: Audio: the sound ", path, " could not be read"));
        return false;
      }

      size_t at = 12;
      bool hasFormat = false;

      while (at + 8 <= data.size()) {
        uint32_t size = 0;
        std::memcpy(&size, data.data() + at + 4, 4);
        const uint8_t* body = data.data() + at + 8;

        if (!std::memcmp(data.data() + at, "fmt ", 4) && size >= 16 && at + 8 + size <= data.size()) {
          std::memcpy(&loop.format, body, 16);
          loop.format.extra = 0;
          hasFormat = true;
        } else if (!std::memcmp(data.data() + at, "data", 4)) {
          size_t bytes = std::min<size_t>(size, data.size() - at - 8);
          loop.pcm.assign(body, body + bytes);
        }

        at += 8 + size_t(size) + (size & 1);
      }

      if (!hasFormat || loop.pcm.empty() || loop.format.tag != 1) {
        Logger::warn(str::format("VR: Audio: the sound ", path, " is no plain PCM sound"));
        return false;
      }

      return true;
    }

    bool fillLoop(Loop& loop) {
      void* one = nullptr;
      void* two = nullptr;
      DWORD oneBytes = 0, twoBytes = 0;

      if (FAILED(method<LockFn>(loop.buffer, SlotLock)(loop.buffer, 0, DWORD(loop.pcm.size()), &one, &oneBytes, &two, &twoBytes, 0)) || !one)
        return false;

      std::memcpy(one, loop.pcm.data(), std::min<size_t>(oneBytes, loop.pcm.size()));
      method<UnlockFn>(loop.buffer, SlotUnlock)(loop.buffer, one, oneBytes, two, twoBytes);
      return true;
    }

    std::wstring defaultDeviceId(void* enumerator, CoFreeFn free) {
      void* device = nullptr;

      // eRender, eConsole: what DirectSound takes as the default
      if (FAILED(method<DefaultDeviceFn>(enumerator, SlotDefaultDevice)(enumerator, 0, 0, &device)) || !device)
        return std::wstring();

      wchar_t* id = nullptr;
      std::wstring result;

      if (SUCCEEDED(method<DeviceIdFn>(device, SlotDeviceId)(device, &id)) && id) {
        result = id;
        free(id);
      }

      method<ReleaseFn>(device, SlotRelease)(device);
      return result;
    }

    // 06/12 round 13 (perf-0512): the default endpoint's friendly name (IMMDevice::OpenPropertyStore, PKEY_Device_FriendlyName), read only
    std::string defaultDeviceName(void* enumerator, CoFreeFn free) {
      struct PropKey { GUID fmtid; DWORD pid; };
      struct PropVar { uint16_t vt, r1, r2, r3; void* p; uint32_t pad; };
      using OpenStoreFn = HRESULT (__stdcall*)(void* self, DWORD access, void** store);
      using GetValueFn  = HRESULT (__stdcall*)(void* self, const PropKey* key, PropVar* value);
      static const PropKey FriendlyName = { { 0xa45c254e, 0xdf1c, 0x4efd, { 0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0 } }, 14 };
      void* device = nullptr;

      if (FAILED(method<DefaultDeviceFn>(enumerator, SlotDefaultDevice)(enumerator, 0, 0, &device)) || !device)
        return "none";

      std::string name = "?";
      void* store = nullptr;

      if (SUCCEEDED(method<OpenStoreFn>(device, 4)(device, 0 /* STGM_READ */, &store)) && store) {
        PropVar value = { };

        if (SUCCEEDED(method<GetValueFn>(store, 5)(store, &FriendlyName, &value)) && value.vt == 31 /* VT_LPWSTR */ && value.p) {
          char text[256] = { };
          WideCharToMultiByte(CP_UTF8, 0, static_cast<const wchar_t*>(value.p), -1, text, sizeof(text) - 1, nullptr, nullptr);
          name = text;
          free(value.p);
        }

        method<ReleaseFn>(store, SlotRelease)(store);
      }

      method<ReleaseFn>(device, SlotRelease)(device);
      return name;
    }

    // The game's own call on its device, on a small buffer
    HRESULT probe(void* device) {
      static const WaveFormat format = { 1, 1, 22050, 44100, 2, 16, 0 };
      BufferDesc desc = { };
      desc.size   = sizeof(desc);
      desc.bytes  = 4410;
      desc.format = &format;

      void* buffer = nullptr;
      HRESULT hr = method<CreateBufferFn>(device, SlotCreateBuffer)(device, &desc, &buffer, nullptr);

      if (SUCCEEDED(hr) && buffer)
        method<ReleaseFn>(buffer, SlotRelease)(buffer);

      return hr;
    }

    // As the game's SetWindow does it, into its fields. The old object is left alone: sounds made on it still hold it, and
    // they only fail
    bool remake(DirectSoundCreateFn create) {
      void* device = nullptr;
      HRESULT hr = create(nullptr, &device, nullptr);

      if (FAILED(hr) || !device) {
        if (g_logs++ < LogMax)
          Logger::warn(str::format("VR: Audio: DirectSound could not be made again (0x", std::hex, uint32_t(hr), std::dec, "), trying again"));

        return false;
      }

      method<CooperativeFn>(device, SlotCooperative)(device, field<HWND>(audio(), AudioWindow), CooperativeLevel);

      BufferDesc desc = { };
      desc.size  = sizeof(desc);
      desc.flags = PrimaryFlags;

      void* primary = nullptr;
      void* listener = nullptr;
      hr = method<CreateBufferFn>(device, SlotCreateBuffer)(device, &desc, &primary, nullptr);

      if (SUCCEEDED(hr) && primary)
        hr = method<QueryFn>(primary, SlotQuery)(primary, reinterpret_cast<const void*>(ListenerIid), &listener);

      if (FAILED(hr) || !primary || !listener) {
        if (g_logs++ < LogMax)
          Logger::warn(str::format("VR: Audio: the new DirectSound gave no listener (0x", std::hex, uint32_t(hr), std::dec, "), trying again"));

        if (primary)
          method<ReleaseFn>(primary, SlotRelease)(primary);

        method<ReleaseFn>(device, SlotRelease)(device);
        return false;
      }

      field<void*>(audio(), AudioDevice)  = device;
      field<void*>(audio(), AudioPrimary) = primary;

      if (uint8_t* object = field<uint8_t*>(audio(), AudioListener))
        field<void*>(object, ListenerInterface) = listener;

      return true;
    }

    DWORD WINAPI watch(void*) {
      HMODULE ole   = LoadLibraryA("ole32.dll");
      HMODULE sound = GetModuleHandleA("dsound.dll");

      auto initialize = ole ? reinterpret_cast<CoInitializeFn>(reinterpret_cast<void*>(GetProcAddress(ole, "CoInitializeEx"))) : nullptr;
      auto coCreate   = ole ? reinterpret_cast<CoCreateFn>(reinterpret_cast<void*>(GetProcAddress(ole, "CoCreateInstance"))) : nullptr;
      auto coFree     = ole ? reinterpret_cast<CoFreeFn>(reinterpret_cast<void*>(GetProcAddress(ole, "CoTaskMemFree"))) : nullptr;
      auto create     = sound ? reinterpret_cast<DirectSoundCreateFn>(reinterpret_cast<void*>(GetProcAddress(sound, "DirectSoundCreate8"))) : nullptr;

      if (!initialize || !coCreate || !coFree || !create) {
        Logger::warn("VR: Audio: no DirectSound or COM here, a lost output device will not be made again");
        return 0;
      }

      initialize(nullptr, COINIT_MULTITHREADED);

      void* enumerator = nullptr;

      if (FAILED(coCreate(ClsidEnumerator, nullptr, CLSCTX_ALL, IidEnumerator, &enumerator)) || !enumerator) {
        Logger::warn("VR: Audio: the devices cannot be listed, a lost output device will not be made again");
        return 0;
      }

      Logger::info("VR: Audio: watching the output device");

      std::wstring current;
      std::string currentName;   // 06/12 round 13
      ULONGLONG    changedAt = 0;
      uint32_t     failures  = 0;

      for (;;) {
        Sleep(1000);

        auto* device = field<void*>(audio(), AudioDevice) ? field<void*>(audio(), AudioDevice) : nullptr;

        if (!device)
          continue;

        ULONGLONG    now = GetTickCount64();
        std::wstring id  = defaultDeviceId(enumerator, coFree);

        if (!id.empty() && id != current) {
          // Not the first look: the game has just made its object on this one
          if (!current.empty()) {
            changedAt = now;

            if (g_logs++ < LogMax) {
              // 06/12 round 13 (perf-0512; 060021: two changes around the lock screen): the wall clock and the endpoints
              SYSTEMTIME t;
              GetLocalTime(&t);
              std::string name = defaultDeviceName(enumerator, coFree);
              Logger::info(str::format("VR: Audio: the default output device changed at ", t.wHour, ":", t.wMinute < 10 ? "0" : "", t.wMinute, ":",
                t.wSecond < 10 ? "0" : "", t.wSecond, ".", t.wMilliseconds, ": '", currentName, "' -> '", name, "'"));
              currentName = name;
            }
          } else {
            currentName = defaultDeviceName(enumerator, coFree);
          }

          current = id;
        }

        HRESULT hr = probe(device);
        failures = FAILED(hr) ? failures + 1 : 0;

        if (failures == 2 && g_logs++ < LogMax)
          Logger::warn(str::format("VR: Audio: DirectSound no longer makes sounds (0x", std::hex, uint32_t(hr), std::dec, ")"));

        bool moved = changedAt && now - changedAt >= SettleMs;

        if ((moved || failures >= 2) && !id.empty() && remake(create)) {
          changedAt = 0;
          failures  = 0;

          if (g_logs++ < LogMax)
            Logger::info("VR: Audio: DirectSound made again on the default device; sounds already playing stay silent until played again");
        }
      }
    }

  }


  // 05/12 round 6 (perf-0512): the low-memory guard (vr_stats.cpp); returns the MB kept now (let go at the next sound read)
  double vrAudioWaveCacheDrop() {
    g_waveDropAsked = true;
    return double(g_waveBytes) / (1024.0 * 1024.0);
  }


  // 05/12 round 7 (perf-0512): a sound file asked to the worker ahead of its first use (the game's thread; nothing read on it)
  void vrAudioPreload(const char* path) {
    if (!path || !*path || g_waves.count(path))
      return;

    asyncAsk(path);
  }


  void vrAudioReadAsyncConfigure(bool on) {
    g_asyncOn = on;
    Logger::info(on ? "VR: Audio: looping voices' loose WAVs read and decoded by a worker thread, the voice starting when the file is in (d3d9.vrAudioReadAsync True)"
                    : "VR: Audio: every sound file read on the game's thread as before (d3d9.vrAudioReadAsync False)");
  }


  void vrAudioWaveCacheConfigure(bool on) {
    g_waveCacheOn = on;
    Logger::info(on ? "VR: Audio: our sound files kept in memory once read, 48 MB at most (d3d9.vrAudioWaveCache True)"
                    : "VR: Audio: our sound files read from disk each time a voice changes file, as before (d3d9.vrAudioWaveCache False)");
  }


  void vrAudioLoop(uint32_t which, const char* path, bool on, float decibels, float pitch) {
    if (which >= VrLoops)
      return;

    Loop& loop = g_loops[which];

    if (!on) {
      if (loop.buffer && loop.playing) {
        method<StopFn>(loop.buffer, SlotStop)(loop.buffer);
        loop.playing = false;
      }

      return;
    }

    // 05/12 jet B: a voice asked for another file than the one it holds (before, the first file stayed on it for good)
    if (loop.read && path && *path && loop.path != path) {
      if (loop.buffer) {
        method<StopFn>(loop.buffer, SlotStop)(loop.buffer);
        method<ReleaseFn>(loop.buffer, SlotRelease)(loop.buffer);
      }

      loop.buffer  = nullptr;
      loop.playing = false;
      loop.read    = false;
      loop.pcm.clear();
    }

    if (!loop.read) {
      loop.read   = true;
      loop.path   = path ? path : "";
      LARGE_INTEGER readFrom, readTo, readFreq;
      QueryPerformanceCounter(&readFrom);
      loop.usable = readWave(loop, path);

      // 05/12 round 7 (perf-0512): its file being read by the worker: asked again next frame (nothing read on this thread)
      if (g_lastPending) {
        loop.read = false;
        loop.usable = false;
        return;
      }

      QueryPerformanceCounter(&readTo);
      QueryPerformanceFrequency(&readFreq);
      // 05/12 (perf-0512 round 2; 052001/052017: the tanks' 'Audio: looping' lines 8-9 times a file, a voice reading another file each
      // shot): the read's time, in the 'looping' line and 'VR: Stats mod' audio_read_ms
      g_lastReadMs = double(readTo.QuadPart - readFrom.QuadPart) * 1000.0 / double(readFreq.QuadPart);
      vrStatsCount(VrStat::AudioReads);
      vrStatsMs(VrStatMs::AudioRead, g_lastReadMs);
    }

    if (!loop.usable || !VrGameMemory::readable(AudioObject, AudioWindow + sizeof(HWND)) || *reinterpret_cast<const uintptr_t*>(AudioObject) != AudioVtable)
      return;

    void* device = field<void*>(audio(), AudioDevice);

    if (!device)
      return;

    // Made again with the game's object, when the output device changes
    if (loop.buffer && loop.device != device) {
      method<ReleaseFn>(loop.buffer, SlotRelease)(loop.buffer);
      loop.buffer  = nullptr;
      loop.playing = false;
    }

    // 06/12 (vrAudioOncePanned): a voice's buffer made with or without the pan control as asked now
    if (loop.buffer && g_panned != g_loopPanCap[which]) {
      method<StopFn>(loop.buffer, SlotStop)(loop.buffer);
      method<ReleaseFn>(loop.buffer, SlotRelease)(loop.buffer);
      loop.buffer  = nullptr;
      loop.playing = false;
    }

    if (!loop.buffer) {
      BufferDesc desc = { };
      desc.size   = sizeof(desc);
      desc.flags  = LoopFlags | (g_panned ? 0x40u : 0u);   // 06/12: DSBCAPS_CTRLPAN for vrAudioOncePanned
      desc.bytes  = DWORD(loop.pcm.size());
      desc.format = &loop.format;

      HRESULT hr = method<CreateBufferFn>(device, SlotCreateBuffer)(device, &desc, &loop.buffer, nullptr);

      if (FAILED(hr) || !loop.buffer || !fillLoop(loop)) {
        Logger::warn(str::format("VR: Audio: the sound ", path, " could not be played (0x", std::hex, uint32_t(hr), std::dec, ")"));

        if (loop.buffer)
          method<ReleaseFn>(loop.buffer, SlotRelease)(loop.buffer);

        loop.buffer = nullptr;
        loop.usable = false;
        return;
      }

      loop.device = device;
      g_loopPanCap[which] = g_panned;
      loop.volume = 1;
      loop.rate   = 0;
      if (!g_panned)   // 06/12: the gun rattle writes its own line a stroke
      Logger::info(str::format("VR: Audio: looping ", path, ", ", loop.format.channels, " channels at ", loop.format.rate, " Hz, ", loop.pcm.size(), " bytes",
        g_lastFromMemory ? str::format(" (from memory, ", g_lastReadMs, " ms)") : str::format(" (its file read in ", g_lastReadMs, " ms)")));
    }

    DWORD status = 0;
    method<StatusFn>(loop.buffer, SlotStatus)(loop.buffer, &status);

    // DSBSTATUS_BUFFERLOST
    if (status & 2) {
      method<RestoreFn>(loop.buffer, SlotRestore)(loop.buffer);
      fillLoop(loop);
      loop.playing = false;
    }

    LONG  volume = LONG(std::min(0.0f, std::max(-100.0f, decibels)) * 100.0f);
    DWORD rate   = DWORD(float(loop.format.rate) * std::min(4.0f, std::max(0.25f, pitch)));

    if (volume != loop.volume) {
      method<VolumeFn>(loop.buffer, SlotVolume)(loop.buffer, volume);
      loop.volume = volume;
    }

    if (g_panned)
      method<PanFn>(loop.buffer, SlotPan)(loop.buffer, g_panValue);

    if (rate != loop.rate) {
      method<FrequencyFn>(loop.buffer, SlotFrequency)(loop.buffer, rate);
      loop.rate = rate;
    }

    // 05/12 B2 (vrAudioOnce): from its start, once
    if (g_once) {
      method<StopFn>(loop.buffer, SlotStop)(loop.buffer);
      method<PositionFn>(loop.buffer, SlotPosition)(loop.buffer, 0);
      method<PlayFn>(loop.buffer, SlotPlay)(loop.buffer, 0, 0, 0);
      loop.playing = false;
      return;
    }

    // DSBSTATUS_PLAYING; DSBPLAY_LOOPING
    if (!loop.playing || !(status & 1)) {
      method<PlayFn>(loop.buffer, SlotPlay)(loop.buffer, 0, 0, 1);
      loop.playing = true;
    }
  }


  void vrAudioOnce(uint32_t which, const char* path, float decibels, float pitch) {
    g_once = true;
    vrAudioLoop(which, path, true, decibels, pitch);
    g_once = false;
  }


  void vrAudioOncePanned(uint32_t which, const char* path, float decibels, float pitch, float panDb) {
    g_panned   = true;
    g_panValue = LONG(std::min(100.0f, std::max(-100.0f, panDb)) * 100.0f);
    vrAudioOnce(which, path, decibels, pitch);
    g_panned   = false;
  }


  void vrAudioDeviceWatch() {
    static bool started = false;

    if (started)
      return;

    started = true;

    if (!VrGameMemory::readable(AudioObject, AudioWindow + sizeof(HWND))
     || *reinterpret_cast<const uintptr_t*>(AudioObject) != AudioVtable) {
      Logger::warn("VR: Audio: the game's audio object is not where it is expected, a lost output device will not be made again");
      return;
    }

    if (VrGameMemory::matchesExact(CopyDeviceSite, CopyDeviceOld, sizeof(CopyDeviceOld))) {
      DWORD protection = 0;
      auto* site = reinterpret_cast<void*>(CopyDeviceSite);

      if (VirtualProtect(site, sizeof(CopyDeviceNew), PAGE_EXECUTE_READWRITE, &protection)) {
        std::memcpy(site, CopyDeviceNew, sizeof(CopyDeviceNew));
        VirtualProtect(site, sizeof(CopyDeviceNew), protection, &protection);
        FlushInstructionCache(GetCurrentProcess(), site, sizeof(CopyDeviceNew));
      }
    } else {
      Logger::warn("VR: Audio: the copying of cached sounds is not the expected code, those may stay silent after a lost device");
    }

    if (HANDLE thread = CreateThread(nullptr, 0, &watch, nullptr, 0, nullptr))
      CloseHandle(thread);
  }

}
