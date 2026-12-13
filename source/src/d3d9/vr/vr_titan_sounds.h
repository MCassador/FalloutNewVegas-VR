#pragma once

namespace dxvk {

  /**
   * \brief Titanfall 2's sounds for the Titan, from <game>\fnvvr\titan_sounds\<name>_NN.wav
   *
   * 25/10 (user: Titanfall's sounds, BT walking, jumping, his voice): extracted from the user's own Titanfall 2
   * (tools\tf2_audio.py, personal use) as 16-bit stereo 44.1 kHz WAV. Played through the system's sound output on a
   * few voices of their own, the cockpit's ambience on a looping one. Without the folder, silent.
   */

  /// One of name_00..name_NN at random (not the last one played), at this volume
  void vrTitanSound(const char* name, float volume = 1.0f);

  /// The same, this many seconds from now
  void vrTitanSoundLater(const char* name, float seconds, float volume = 1.0f);

  /// The looping voice (the cockpit's ambience): name playing on and on, or stopped
  void vrTitanLoop(const char* name, bool on, float volume = 1.0f);

  /// The sounds waiting to be played, each frame
  void vrTitanSoundsUpdate(float dt);

  /// All the Titan's sounds louder or quieter (0 for none)
  void vrSetTitanSoundVolume(float volume);

}
