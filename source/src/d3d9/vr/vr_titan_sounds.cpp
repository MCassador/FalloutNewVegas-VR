#include "vr_titan_sounds.h"

#include <windows.h>
#include <mmsystem.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <map>
#include <random>
#include <string>
#include <vector>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

namespace dxvk {

  namespace {

    // winmm, loaded when first needed (the game's own sound stays as it is)
    using OpenFn      = MMRESULT (WINAPI*)(LPHWAVEOUT, UINT, LPCWAVEFORMATEX, DWORD_PTR, DWORD_PTR, DWORD);
    using HeaderFn    = MMRESULT (WINAPI*)(HWAVEOUT, LPWAVEHDR, UINT);
    using ResetFn     = MMRESULT (WINAPI*)(HWAVEOUT);

    constexpr uint32_t VoiceCount  = 8;
    constexpr uint32_t MaxVariants = 32;
    constexpr uint32_t SampleRate  = 44100;

    struct Voice {
      HWAVEOUT             device = nullptr;
      WAVEHDR              header = { };
      std::vector<int16_t> samples;
      bool                 queued = false;
      uint64_t             started = 0;
    };

    struct Later {
      std::string name;
      float       seconds;
      float       volume;
    };

    bool        g_tried   = false;
    bool        g_ready   = false;
    float       g_volume  = 0.8f;
    std::string g_folder;
    OpenFn      g_open    = nullptr;
    HeaderFn    g_prepare = nullptr;
    HeaderFn    g_unprepare = nullptr;
    HeaderFn    g_write   = nullptr;
    ResetFn     g_reset   = nullptr;
    std::array<Voice, VoiceCount> g_voices;
    Voice       g_loop;
    std::string g_loopName;
    uint64_t    g_played  = 0;
    std::map<std::string, std::vector<std::vector<int16_t>>> g_clips;
    std::map<std::string, uint32_t> g_last;
    std::vector<Later> g_later;
    std::mt19937 g_random { 7274 };

    // A 16-bit stereo WAV's samples (other formats are not loaded)
    bool readWav(const std::string& path, std::vector<int16_t>& samples) {
      std::ifstream file(path, std::ios::binary);

      if (!file)
        return false;

      std::vector<char> data((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());

      if (data.size() < 44 || std::memcmp(data.data(), "RIFF", 4) || std::memcmp(data.data() + 8, "WAVE", 4))
        return false;

      size_t at = 12;
      bool format = false;

      while (at + 8 <= data.size()) {
        uint32_t size;
        std::memcpy(&size, data.data() + at + 4, 4);

        if (!std::memcmp(data.data() + at, "fmt ", 4) && size >= 16) {
          uint16_t tag, channels, bits;
          uint32_t rate;
          std::memcpy(&tag, data.data() + at + 8, 2);
          std::memcpy(&channels, data.data() + at + 10, 2);
          std::memcpy(&rate, data.data() + at + 12, 4);
          std::memcpy(&bits, data.data() + at + 22, 2);
          format = tag == 1 && channels == 2 && bits == 16 && rate == SampleRate;
        } else if (!std::memcmp(data.data() + at, "data", 4) && format) {
          size = std::min<uint32_t>(size, uint32_t(data.size() - at - 8));
          samples.resize(size / 2);
          std::memcpy(samples.data(), data.data() + at + 8, samples.size() * 2);
          return !samples.empty();
        }

        at += 8 + size + (size & 1);
      }

      return false;
    }

    const std::vector<std::vector<int16_t>>& clips(const std::string& name) {
      auto found = g_clips.find(name);

      if (found != g_clips.end())
        return found->second;

      auto& list = g_clips[name];

      for (uint32_t k = 0; k < MaxVariants; k++) {
        char file[16];
        std::snprintf(file, sizeof(file), "_%02u.wav", k);
        std::vector<int16_t> samples;

        if (!readWav(g_folder + name + file, samples))
          break;

        list.push_back(std::move(samples));
      }

      Logger::info(str::format("VR: Titan: sound '", name, "', ", list.size(), " variants"));

      // 13/11 (user: no jump or dash sound; every D: log said "0 variants": its fnvvr\titan_sounds had only the parachute's 8 files)
      if (list.empty())
        Logger::warn(str::format("VR: Titan: NO FILE for the sound '", name, "' (", g_folder, name, "_00.wav): copy the Titanfall sounds (fnvvr\\titan_sounds, 148 .wav) into the game folder"));
      return list;
    }

    bool init() {
      if (g_tried)
        return g_ready;

      g_tried = true;

      char exe[MAX_PATH] = { };
      GetModuleFileNameA(nullptr, exe, MAX_PATH);
      g_folder = exe;
      g_folder = g_folder.substr(0, g_folder.find_last_of("\\/") + 1) + "fnvvr\\titan_sounds\\";

      if (GetFileAttributesA(g_folder.c_str()) == INVALID_FILE_ATTRIBUTES) {
        Logger::info(str::format("VR: Titan: no Titanfall sounds in ", g_folder, ", the Titan stays silent"));
        return false;
      }

      HMODULE winmm = LoadLibraryA("winmm.dll");

      if (winmm) {
        g_open      = reinterpret_cast<OpenFn>(reinterpret_cast<void*>(GetProcAddress(winmm, "waveOutOpen")));
        g_prepare   = reinterpret_cast<HeaderFn>(reinterpret_cast<void*>(GetProcAddress(winmm, "waveOutPrepareHeader")));
        g_unprepare = reinterpret_cast<HeaderFn>(reinterpret_cast<void*>(GetProcAddress(winmm, "waveOutUnprepareHeader")));
        g_write     = reinterpret_cast<HeaderFn>(reinterpret_cast<void*>(GetProcAddress(winmm, "waveOutWrite")));
        g_reset     = reinterpret_cast<ResetFn>(reinterpret_cast<void*>(GetProcAddress(winmm, "waveOutReset")));
      }

      if (!g_open || !g_prepare || !g_unprepare || !g_write || !g_reset) {
        Logger::warn("VR: Titan: no system sound output (winmm), the Titan stays silent");
        return false;
      }

      WAVEFORMATEX format = { };
      format.wFormatTag      = WAVE_FORMAT_PCM;
      format.nChannels       = 2;
      format.nSamplesPerSec  = SampleRate;
      format.wBitsPerSample  = 16;
      format.nBlockAlign     = 4;
      format.nAvgBytesPerSec = SampleRate * 4;

      for (Voice& voice : g_voices) {
        if (g_open(&voice.device, WAVE_MAPPER, &format, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR)
          voice.device = nullptr;
      }

      if (g_open(&g_loop.device, WAVE_MAPPER, &format, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR)
        g_loop.device = nullptr;

      g_ready = g_voices[0].device != nullptr;
      Logger::info(g_ready ? str::format("VR: Titan: Titanfall's sounds from ", g_folder)
                           : std::string("VR: Titan: the sound output did not open, the Titan stays silent"));
      return g_ready;
    }

    void stop(Voice& voice) {
      if (!voice.queued)
        return;

      g_reset(voice.device);
      g_unprepare(voice.device, &voice.header, sizeof(voice.header));
      voice.queued = false;
    }

    void play(Voice& voice, const std::vector<int16_t>& clip, float volume, bool loop) {
      stop(voice);

      voice.samples.resize(clip.size());

      for (size_t i = 0; i < clip.size(); i++)
        voice.samples[i] = int16_t(std::clamp(float(clip[i]) * volume, -32768.0f, 32767.0f));

      voice.header = { };
      voice.header.lpData         = reinterpret_cast<LPSTR>(voice.samples.data());
      voice.header.dwBufferLength = DWORD(voice.samples.size() * 2);

      if (loop) {
        voice.header.dwFlags = WHDR_BEGINLOOP | WHDR_ENDLOOP;
        voice.header.dwLoops = 0x7FFFFFFF;
      }

      if (g_prepare(voice.device, &voice.header, sizeof(voice.header)) != MMSYSERR_NOERROR)
        return;

      voice.queued  = g_write(voice.device, &voice.header, sizeof(voice.header)) == MMSYSERR_NOERROR;
      voice.started = ++g_played;
    }

    const std::vector<int16_t>* pick(const std::string& name) {
      const auto& list = clips(name);

      if (list.empty())
        return nullptr;

      uint32_t k = uint32_t(g_random() % list.size());
      auto last = g_last.find(name);

      if (list.size() > 1 && last != g_last.end() && last->second == k)
        k = (k + 1) % uint32_t(list.size());

      g_last[name] = k;
      return &list[k];
    }

  }


  // 05/12 round 7 (perf-0512; 052225 L12858: the parachute's opening frame 47.9 ms with 'Titan: Titanfall's sounds from' (winmm opened) and
  // 'sound chute_pull, 2 variants' (its WAVs read)): both done on a main-menu frame
  void vrTitanSoundsWarmup() {
    if (init())
      clips("chute_pull");
  }


  void vrTitanSound(const char* name, float volume) {
    if (g_volume <= 0.0f || !init())
      return;

    const std::vector<int16_t>* clip = pick(name);

    if (!clip)
      return;

    // A voice done playing, or else the one playing longest
    Voice* free = nullptr;

    for (Voice& voice : g_voices) {
      if (!voice.device)
        continue;

      if (!voice.queued || (voice.header.dwFlags & WHDR_DONE)) {
        free = &voice;
        break;
      }

      if (!free || voice.started < free->started)
        free = &voice;
    }

    if (free)
      play(*free, *clip, volume * g_volume, false);
  }


  void vrTitanSoundLater(const char* name, float seconds, float volume) {
    g_later.push_back({ name, seconds, volume });
  }


  void vrTitanLoop(const char* name, bool on, float volume) {
    if (!on) {
      if (g_ready && g_loop.device)
        stop(g_loop);

      g_loopName.clear();
      return;
    }

    if (g_loopName == name || g_volume <= 0.0f || !init() || !g_loop.device)
      return;

    if (const std::vector<int16_t>* clip = pick(name)) {
      play(g_loop, *clip, volume * g_volume, true);
      g_loopName = name;
    }
  }


  void vrTitanSoundsUpdate(float dt) {
    for (size_t i = 0; i < g_later.size(); ) {
      g_later[i].seconds -= dt;

      if (g_later[i].seconds <= 0.0f) {
        Later due = g_later[i];
        g_later.erase(g_later.begin() + i);
        vrTitanSound(due.name.c_str(), due.volume);
      } else {
        i++;
      }
    }
  }


  void vrSetTitanSoundVolume(float volume) {
    g_volume = std::clamp(volume, 0.0f, 2.0f);
  }

}
