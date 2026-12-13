#pragma once

namespace dxvk {

  /**
   * \brief 08/11: keeps the game's sounds on the output device Windows is using
   *
   * The game makes one DirectSound object when it starts and never again. When the device goes (the Virtual Desktop's
   * connection drops and comes back), every sound after that fails to be made ("Could not create DSound buffer" in
   * falloutnv_error.log) and only the music, which plays another way, is left. A thread looks once a second at the default
   * device and at whether the object still makes sounds, and makes it again in the game's place when needed.
   * Starts once, from the first frame in the game.
   */
  void vrAudioDeviceWatch();

  /**
   * \brief 08/11 (user: no rotor heard in flight): a looped sound of its own on the game's DirectSound object (the game's looped
   *    sounds of this mod stay silent in VR, played by its script or by \c vrPlayGameSound, the cause not known)
   *
   * \param [in] which One of a few, 0 to 5 (0, 1 cockpit; 2, 3 parachute; 4 the other's aircraft; 5 the called Vertibird)
   * \param [in] path The file, a plain PCM WAV, as the game finds it (Data\Sound\...)
   * \param [in] on Plays while true
   * \param [in] decibels Its volume, 0 for as the file is
   * \param [in] pitch Its speed, 1 for as the file is
   */
  void vrAudioLoop(uint32_t which, const char* path, bool on, float decibels, float pitch);

  /// 05/12 B2: the same voices (\c which up to 23), the sound played once from its start (a shot, a cue)
  void vrAudioOnce(uint32_t which, const char* path, float decibels, float pitch);

  /// 06/12 (vr_gun_rattle.cpp): vrAudioOnce on a voice made with a pan control; \p panDb > 0 the left ear this much quieter (the sound
  /// to the right), < 0 the right one; its buffer's 'looping' line not written (the caller logs its own)
  void vrAudioOncePanned(uint32_t which, const char* path, float decibels, float pitch, float panDb);

  /// 05/12 round 7 (perf-0512): a looping voice's file read off the game's thread ahead of its first use (d3d9.vrAudioReadAsync); call it
  /// when a vehicle / feature whose sounds come next is called (its files fit the 48 MB kept: the least recently used let go)
  void vrAudioPreload(const char* path);

  void vrAudioReadAsyncConfigure(bool on);

}
