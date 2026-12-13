#include "vr_voice.h"

#include <windows.h>
#include <mmsystem.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <deque>
#include <vector>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

namespace dxvk {

  namespace {

    constexpr uint32_t Rate       = 16000;
    constexpr uint32_t Frame      = VrVoiceFrameSamples;
    constexpr uint32_t InBuffers  = 8;
    constexpr uint32_t OutBuffers = 16;
    // Frames held before a voice starts playing (120 ms), and at most queued (the rest dropped: no growing delay)
    constexpr uint32_t StartAfter = 3;
    constexpr uint32_t MostQueued = 10;
    // Frames still sent after the voice fell under the gate (0.4 s)
    constexpr uint32_t Hangover   = 10;
    // The gate: a frame's loudness (its RMS, of 32768) to open it, by the menu's choice
    constexpr float    Gates[3]   = { 250.0f, 600.0f, 1400.0f };
    constexpr size_t   MostOut    = 16;

    using InOpenFn      = MMRESULT (WINAPI*)(LPHWAVEIN, UINT, LPCWAVEFORMATEX, DWORD_PTR, DWORD_PTR, DWORD);
    using InHeaderFn    = MMRESULT (WINAPI*)(HWAVEIN, LPWAVEHDR, UINT);
    using InHandleFn    = MMRESULT (WINAPI*)(HWAVEIN);
    using OutOpenFn     = MMRESULT (WINAPI*)(LPHWAVEOUT, UINT, LPCWAVEFORMATEX, DWORD_PTR, DWORD_PTR, DWORD);
    using OutHeaderFn   = MMRESULT (WINAPI*)(HWAVEOUT, LPWAVEHDR, UINT);
    using OutHandleFn   = MMRESULT (WINAPI*)(HWAVEOUT);

    struct Winmm {
      bool        tried = false;
      bool        ready = false;
      InOpenFn    inOpen = nullptr;
      InHeaderFn  inPrepare = nullptr, inUnprepare = nullptr, inAdd = nullptr;
      InHandleFn  inStart = nullptr, inReset = nullptr, inClose = nullptr;
      OutOpenFn   outOpen = nullptr;
      OutHeaderFn outPrepare = nullptr, outUnprepare = nullptr, outWrite = nullptr;
      OutHandleFn outReset = nullptr, outClose = nullptr;
    } g_mm;

    using InCountFn = UINT (WINAPI*)();
    InCountFn g_inCount = nullptr;
    bool winmm() {
      if (g_mm.tried)
        return g_mm.ready;

      g_mm.tried = true;
      HMODULE dll = LoadLibraryA("winmm.dll");

      if (!dll)
        return false;

      auto proc = [dll] (const char* name) { return reinterpret_cast<void*>(GetProcAddress(dll, name)); };
      g_mm.inOpen       = reinterpret_cast<InOpenFn>(proc("waveInOpen"));
      g_mm.inPrepare    = reinterpret_cast<InHeaderFn>(proc("waveInPrepareHeader"));
      g_mm.inUnprepare  = reinterpret_cast<InHeaderFn>(proc("waveInUnprepareHeader"));
      g_mm.inAdd        = reinterpret_cast<InHeaderFn>(proc("waveInAddBuffer"));
      g_mm.inStart      = reinterpret_cast<InHandleFn>(proc("waveInStart"));
      g_mm.inReset      = reinterpret_cast<InHandleFn>(proc("waveInReset"));
      g_mm.inClose      = reinterpret_cast<InHandleFn>(proc("waveInClose"));
      g_mm.outOpen      = reinterpret_cast<OutOpenFn>(proc("waveOutOpen"));
      g_mm.outPrepare   = reinterpret_cast<OutHeaderFn>(proc("waveOutPrepareHeader"));
      g_mm.outUnprepare = reinterpret_cast<OutHeaderFn>(proc("waveOutUnprepareHeader"));
      g_mm.outWrite     = reinterpret_cast<OutHeaderFn>(proc("waveOutWrite"));
      g_mm.outReset     = reinterpret_cast<OutHandleFn>(proc("waveOutReset"));
      g_mm.outClose     = reinterpret_cast<OutHandleFn>(proc("waveOutClose"));
      g_inCount         = reinterpret_cast<InCountFn>(proc("waveInGetNumDevs"));
      g_mm.ready = g_mm.inOpen && g_mm.inPrepare && g_mm.inUnprepare && g_mm.inAdd && g_mm.inStart && g_mm.inReset && g_mm.inClose
                && g_mm.outOpen && g_mm.outPrepare && g_mm.outUnprepare && g_mm.outWrite && g_mm.outReset && g_mm.outClose;

      if (!g_mm.ready)
        Logger::warn("VR: Voice: winmm's wave functions were not found, no voice");

      return g_mm.ready;
    }

    WAVEFORMATEX voiceFormat() {
      WAVEFORMATEX format = { };
      format.wFormatTag      = WAVE_FORMAT_PCM;
      format.nChannels       = 1;
      format.nSamplesPerSec  = Rate;
      format.wBitsPerSample  = 16;
      format.nBlockAlign     = 2;
      format.nAvgBytesPerSec = Rate * 2;
      return format;
    }

    // ---- IMA ADPCM ----

    constexpr int16_t StepTable[89] = {
      7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107, 118,
      130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963, 1060, 1166,
      1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845,
      8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767,
    };
    constexpr int8_t IndexTable[16] = { -1, -1, -1, -1, 2, 4, 6, 8, -1, -1, -1, -1, 2, 4, 6, 8 };

    struct Adpcm {
      int32_t predictor = 0;
      int32_t index = 0;
    };

    uint8_t encodeSample(Adpcm& s, int32_t sample) {
      int32_t step  = StepTable[s.index];
      int32_t diff  = sample - s.predictor;
      uint8_t code  = 0;

      if (diff < 0) {
        code = 8;
        diff = -diff;
      }

      int32_t delta = step >> 3;

      if (diff >= step) { code |= 4; diff -= step; delta += step; }
      step >>= 1;
      if (diff >= step) { code |= 2; diff -= step; delta += step; }
      step >>= 1;
      if (diff >= step) { code |= 1; delta += step; }

      s.predictor = std::clamp(s.predictor + ((code & 8) ? -delta : delta), -32768, 32767);
      s.index     = std::clamp(s.index + IndexTable[code], 0, 88);
      return code;
    }

    int16_t decodeSample(Adpcm& s, uint8_t code) {
      int32_t step  = StepTable[s.index];
      int32_t delta = step >> 3;

      if (code & 4) delta += step;
      if (code & 2) delta += step >> 1;
      if (code & 1) delta += step >> 2;

      s.predictor = std::clamp(s.predictor + ((code & 8) ? -delta : delta), -32768, 32767);
      s.index     = std::clamp(s.index + IndexTable[code], 0, 88);
      return int16_t(s.predictor);
    }

    // ---- The microphone ----

    struct Mic {
      HWAVEIN  handle = nullptr;
      WAVEHDR  headers[InBuffers] = { };
      std::vector<int16_t> samples;
      Adpcm    state;
      uint16_t sequence = 0;
      uint32_t hang = 0;
      bool     failed = false;
      bool     speaking = false;
      uint32_t frames = 0, sent = 0;
      float    loudest = 0.0f;
      uint32_t next = 0;
      // 10/11 (MODWVR's idea): the device open (-1 Windows' default), how long it heard only silence, those tried
      int      device = -1;
      uint32_t silentFrames = 0;
      int      tried = 0;
    } g_mic;


    std::deque<VrVoicePacket> g_out;

    void closeMic() {
      if (!g_mic.handle)
        return;

      g_mm.inReset(g_mic.handle);

      for (WAVEHDR& header : g_mic.headers) {
        if (header.dwFlags & WHDR_PREPARED)
          g_mm.inUnprepare(g_mic.handle, &header, sizeof(header));
      }

      g_mm.inClose(g_mic.handle);
      g_mic.handle = nullptr;
      g_mic.speaking = false;
      g_mic.hang = 0;
      g_out.clear();
      Logger::info("VR: Voice: the microphone closed");
    }

    void openMic() {
      if (g_mic.handle || g_mic.failed || !winmm())
        return;

      WAVEFORMATEX format = voiceFormat();
      MMRESULT result = g_mm.inOpen(&g_mic.handle, g_mic.device < 0 ? WAVE_MAPPER : UINT(g_mic.device), &format, 0, 0, CALLBACK_NULL);

      if (result != MMSYSERR_NOERROR || !g_mic.handle) {
        g_mic.handle = nullptr;

        // Another one of the list that did not open: back to Windows' default
        if (g_mic.device >= 0) {
          Logger::warn(str::format("VR: Voice: microphone ", g_mic.device, " did not open (", result, "): Windows' default again"));
          g_mic.device = -1;
          return;
        }

        g_mic.failed = true;
        Logger::warn(str::format("VR: Voice: Windows' default microphone did not open (", result, "): no voice of ours (theirs is still heard)"));
        return;
      }

      g_mic.silentFrames = 0;

      g_mic.samples.assign(InBuffers * Frame, 0);
      g_mic.next = 0;

      for (uint32_t i = 0; i < InBuffers; i++) {
        WAVEHDR& header = g_mic.headers[i];
        header = WAVEHDR { };
        header.lpData = reinterpret_cast<LPSTR>(&g_mic.samples[i * Frame]);
        header.dwBufferLength = Frame * sizeof(int16_t);
        g_mm.inPrepare(g_mic.handle, &header, sizeof(header));
        g_mm.inAdd(g_mic.handle, &header, sizeof(header));
      }

      g_mm.inStart(g_mic.handle);
      Logger::info("VR: Voice: Windows' default microphone open, 16 kHz; sent while someone speaks");
    }

    void codeFrame(const int16_t* samples, uint32_t count, uint32_t gate) {
      double power = 0.0;

      for (uint32_t i = 0; i < count; i++)
        power += double(samples[i]) * double(samples[i]);

      float rms = count ? float(std::sqrt(power / double(count))) : 0.0f;
      g_mic.frames++;

      // Nothing at all (not even a room's hiss): muted, unplugged, or not the one in use
      if (rms < 1.5f)
        g_mic.silentFrames++;
      else
        g_mic.silentFrames = 0;
      g_mic.loudest = std::max(g_mic.loudest, rms);

      if (rms >= Gates[std::min(gate, 2u)])
        g_mic.hang = Hangover;
      else if (g_mic.hang)
        g_mic.hang--;

      bool speaking = g_mic.hang > 0;

      if (speaking != g_mic.speaking) {
        g_mic.speaking = speaking;

        // A new phrase: the coder starts again from its first sample
        if (speaking)
          g_mic.state = Adpcm { samples[0], 0 };
      }

      if (!speaking || count != Frame)
        return;

      VrVoicePacket packet = { };
      packet.magic     = VrVoiceMagic;
      packet.sequence  = g_mic.sequence++;
      packet.predictor = int16_t(g_mic.state.predictor);
      packet.index     = uint8_t(g_mic.state.index);
      packet.level     = uint8_t(std::min(rms / 64.0f, 255.0f));

      for (uint32_t i = 0; i < Frame; i += 2) {
        uint8_t low  = encodeSample(g_mic.state, samples[i]);
        uint8_t high = encodeSample(g_mic.state, samples[i + 1]);
        packet.data[i / 2] = uint8_t(low | (high << 4));
      }

      if (g_out.size() >= MostOut)
        g_out.pop_front();

      g_out.push_back(packet);
      g_mic.sent++;
    }

    void readMic(uint32_t gate) {
      if (!g_mic.handle)
        return;

      // Filled in the order they were given: the next one in turn, while it is done
      for (uint32_t pass = 0; pass < InBuffers; pass++) {
        WAVEHDR* done = &g_mic.headers[g_mic.next];

        if (!(done->dwFlags & WHDR_DONE))
          return;

        g_mic.next = (g_mic.next + 1) % InBuffers;

        codeFrame(reinterpret_cast<const int16_t*>(done->lpData), done->dwBytesRecorded / sizeof(int16_t), gate);
        done->dwFlags &= ~WHDR_DONE;
        done->dwBytesRecorded = 0;
        g_mm.inAdd(g_mic.handle, done, sizeof(*done));
      }
    }

    // ---- The others' voices ----

    struct Speaker {
      HWAVEOUT handle = nullptr;
      WAVEHDR  headers[OutBuffers] = { };
      bool     held[OutBuffers] = { };
      std::vector<int16_t> samples;
      std::vector<uint32_t> pending;
      uint16_t lastSequence = 0;
      bool     hasSequence = false;
      bool     failed = false;
      DWORD    heard = 0;
      uint32_t played = 0, dropped = 0;
    } g_speakers[VrVoiceSpeakers];

    bool openSpeaker(Speaker& speaker, uint32_t which) {
      if (speaker.handle)
        return true;

      if (speaker.failed || !winmm())
        return false;

      WAVEFORMATEX format = voiceFormat();

      if (g_mm.outOpen(&speaker.handle, WAVE_MAPPER, &format, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR || !speaker.handle) {
        speaker.handle = nullptr;
        speaker.failed = true;
        Logger::warn("VR: Voice: the sound output for another player's voice did not open");
        return false;
      }

      speaker.samples.assign(OutBuffers * Frame, 0);

      for (uint32_t i = 0; i < OutBuffers; i++) {
        WAVEHDR& header = speaker.headers[i];
        header = WAVEHDR { };
        header.lpData = reinterpret_cast<LPSTR>(&speaker.samples[i * Frame]);
        header.dwBufferLength = Frame * sizeof(int16_t);
        g_mm.outPrepare(speaker.handle, &header, sizeof(header));
        speaker.held[i] = false;
      }

      Logger::info(str::format("VR: Voice: another player's voice (", which, ") plays on the default sound output"));
      return true;
    }

    void closeSpeaker(Speaker& speaker) {
      if (!speaker.handle)
        return;

      g_mm.outReset(speaker.handle);

      for (WAVEHDR& header : speaker.headers) {
        if (header.dwFlags & WHDR_PREPARED)
          g_mm.outUnprepare(speaker.handle, &header, sizeof(header));
      }

      g_mm.outClose(speaker.handle);
      speaker.handle = nullptr;
      speaker.pending.clear();
      speaker.hasSequence = false;
    }

    uint32_t queued(const Speaker& speaker) {
      uint32_t count = 0;

      for (const WAVEHDR& header : speaker.headers)
        count += (header.dwFlags & WHDR_INQUEUE) ? 1 : 0;

      return count;
    }

  }


  namespace {
    // 12/11 (the host panel's MIC button): our microphone muted for the process (closed: nothing is read or sent)
    std::atomic<bool> g_muted { false };
  }


  void vrVoiceSetMuted(bool muted) {
    g_muted.store(muted);
  }


  bool vrVoiceMuted() {
    return g_muted.load();
  }


  void vrVoiceUpdate(bool wanted, uint32_t gate) {
    wanted = wanted && !g_muted.load();

    if (wanted)
      openMic();
    else
      closeMic();

    readMic(gate);

    // 10/11 (the review: a headset's microphone through Virtual Desktop sends nothing at all while one is quiet, so
    // walking to the next of the list left a working one for a webcam's): 30 s of nothing at all only told in the log
    if (g_mic.handle && g_mic.silentFrames > 30 * Rate / Frame) {
      g_mic.silentFrames = 0;
      int count = g_inCount ? int(g_inCount()) : 0;

      if (g_mic.tried++ < 3)
        Logger::warn(str::format("VR: Voice: Windows' default microphone heard nothing at all for 30 s (muted, or not the headset's?); ",
          count, " microphones on this PC: choose the headset's as Windows' default"));
    }

    // Someone silent a while: his output closed (it is opened again with his next word)
    DWORD now = GetTickCount();

    for (Speaker& speaker : g_speakers) {
      // A phrase too short to start: what is held plays now
      if (speaker.handle && !speaker.pending.empty() && now - speaker.heard > 200) {
        for (uint32_t index : speaker.pending) {
          speaker.held[index] = false;
          g_mm.outWrite(speaker.handle, &speaker.headers[index], sizeof(WAVEHDR));
          speaker.played++;
        }

        speaker.pending.clear();
      }

      if (speaker.handle && now - speaker.heard > 15000 && !queued(speaker))
        closeSpeaker(speaker);
    }

    static DWORD nextLog = 0;

    if (g_mic.handle && now >= nextLog) {
      nextLog = now + 30000;
      Logger::info(str::format("VR: Voice: the microphone's last 30 s: ", g_mic.frames, " frames, the loudest ", int(g_mic.loudest),
        " (the gate ", int(Gates[std::min(gate, 2u)]), "), ", g_mic.sent, " sent; heard ", g_speakers[0].played, " played, ",
        g_speakers[0].dropped, " dropped"));
      g_mic.frames = g_mic.sent = 0;
      g_mic.loudest = 0.0f;
    }
  }


  bool vrVoiceTake(VrVoicePacket& packet) {
    if (g_out.empty())
      return false;

    packet = g_out.front();
    g_out.pop_front();
    return true;
  }


  void vrVoicePlay(uint32_t which, const VrVoicePacket& packet) {
    if (which >= VrVoiceSpeakers || packet.magic != VrVoiceMagic || packet.index > 88)
      return;

    Speaker& speaker = g_speakers[which];
    DWORD now = GetTickCount();

    // Late or twice (a new phrase after a silence starts anew)
    if (speaker.hasSequence && now - speaker.heard < 1000 && int16_t(packet.sequence - speaker.lastSequence) <= 0)
      return;

    speaker.hasSequence  = true;
    speaker.lastSequence = packet.sequence;
    speaker.heard        = now;

    if (!openSpeaker(speaker, which))
      return;

    uint32_t inQueue = queued(speaker);

    if (inQueue >= MostQueued) {
      speaker.dropped++;
      return;
    }

    // A free buffer: not playing, not held back for the start
    uint32_t free = OutBuffers;

    for (uint32_t i = 0; i < OutBuffers && free == OutBuffers; i++) {
      if (!(speaker.headers[i].dwFlags & WHDR_INQUEUE) && !speaker.held[i])
        free = i;
    }

    if (free == OutBuffers) {
      speaker.dropped++;
      return;
    }

    Adpcm state = { packet.predictor, packet.index };
    int16_t* out = &speaker.samples[free * Frame];

    for (uint32_t i = 0; i < Frame; i += 2) {
      out[i]     = decodeSample(state, uint8_t(packet.data[i / 2] & 0x0F));
      out[i + 1] = decodeSample(state, uint8_t(packet.data[i / 2] >> 4));
    }

    WAVEHDR& header = speaker.headers[free];
    header.dwBufferLength = Frame * sizeof(int16_t);

    // Nothing playing: held until a few are in, so the link's jitter does not cut it
    if (!inQueue) {
      speaker.held[free] = true;
      speaker.pending.push_back(free);

      if (speaker.pending.size() < StartAfter)
        return;

      for (uint32_t index : speaker.pending) {
        speaker.held[index] = false;
        g_mm.outWrite(speaker.handle, &speaker.headers[index], sizeof(WAVEHDR));
        speaker.played++;
      }

      speaker.pending.clear();
      return;
    }

    g_mm.outWrite(speaker.handle, &header, sizeof(header));
    speaker.played++;
  }


  bool vrVoiceSpeaking() {
    return g_mic.speaking;
  }

}
