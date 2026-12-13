#pragma once

#include <cstdint>

namespace dxvk {

  /**
   * \brief 09/11 (user, co-op: "we can't talk to each other in the game"): voice between the players' FNVVR
   *
   * The default microphone (Windows', the headset's own with Virtual Desktop or SteamVR) at 16 kHz, cut in 40 ms
   * frames, sent only while someone speaks (a gate on its loudness, kept open 0.4 s after), 4 bits a sample (IMA
   * ADPCM, the coder's state in each packet, so one lost does not spoil the next); each other player's voice on a
   * waveOut of its own, started 120 ms behind so the link's jitter does not cut it. Only on the game's main thread.
   */
  constexpr uint32_t VrVoiceMagic        = 0x31414E46;  // "FNA1"
  constexpr uint32_t VrVoiceFrameSamples = 640;
  constexpr uint32_t VrVoiceSpeakers     = 4;

#pragma pack(push, 1)
  struct VrVoicePacket {
    uint32_t magic;
    uint16_t sequence;
    int16_t  predictor;
    uint8_t  index;
    uint8_t  level;
    uint16_t unused;
    uint8_t  data[VrVoiceFrameSamples / 2];
  };
#pragma pack(pop)

  /**
   * \brief Each frame: the microphone open while \p wanted (someone to talk to, the menu's voice on), its frames
   *        read and coded; \p gate 0 (sensitive) to 2 (only loud speech)
   */
  void vrVoiceUpdate(bool wanted, uint32_t gate);

  /// 12/11 (the host panel's MIC button): our microphone muted (closed, nothing sent) until unmuted; any thread
  void vrVoiceSetMuted(bool muted);
  bool vrVoiceMuted();

  /**
   * \brief A coded frame of ours to send, oldest first; false when none is waiting
   */
  bool vrVoiceTake(VrVoicePacket& packet);

  /**
   * \brief Another player's frame (\p speaker: which of them, 0 to 3), played on his own output
   */
  void vrVoicePlay(uint32_t speaker, const VrVoicePacket& packet);

  /**
   * \brief Whether we are sending our voice now (for the log)
   */
  bool vrVoiceSpeaking();

}
