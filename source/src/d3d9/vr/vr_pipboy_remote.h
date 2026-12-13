#pragma once

#include <cstdint>
#include <vector>

namespace dxvk {

  /**
   * \brief 12/11 (user, co-op: "the Pip-Boy keeps the last image, my friend cannot see it live; the green screen, the
   *    light, does not light up for him either, each his own"): the other players' Pip-Boys as they really are
   *
   * Sender: while our Pip-Boy is open (InterfaceManager+0x4BC is 3) and someone is near, its menu's image, as the game
   * draws it (VrMenuCapture), is read back four times a second, made 192x144 (two linear halvings and a third step),
   * kept as 4-bit brightness with one colour for the whole picture (the HUD's, as drawn), and sent in bands of 4 rows,
   * each run-length coded, only the bands that changed (all of them every 2 s), packets under 1000 bytes ("FNS1").
   * The read back is one capture late (no wait for the GPU).
   *
   * Receiver: the bands rebuild his picture; the nearest player's that is open is put, once per frame it changed, into
   * a rendered texture borrowed from the game, and his third-person Pip-Boy's screen ("pipboyscreen", a
   * BSShaderNoLightingProperty) shows it during the world's scene pass only (the property is the model's, shared
   * between its copies: put back right after). Closed or silent for 1.5 s, it fades out in 0.6 s.
   *
   * The glow ("PipboyLightEffect" of his Pip-Boy) during the scene pass: shown on his model only while his light is on
   * or his Pip-Boy open (his pose's flags), its alpha full meanwhile (the game sets it on the shared property by our own
   * light), hidden otherwise; all put back after the pass.
   *
   * Only used on the game's main thread.
   */

  /// "FNS1": a band packet of a player's Pip-Boy screen
  constexpr uint32_t VrPipScreenMagic = 0x31534E46;

  /// Sender, once per frame (vrNetUpdate): whether any other player is here, and near enough to be sent the screen
  void vrPipScreenSendTick(bool anyPeer, bool anyoneNear);

  /// Sender: the packets made since, moved out (each at most 1000 bytes)
  void vrPipScreenTakeOutgoing(std::vector<std::vector<uint8_t>>& out);

  /// Sender: what went out (for the log): to how many players, the bytes, how many were too far
  void vrPipScreenSentTo(uint32_t players, uint32_t bytes, uint32_t distant);

  /// Receiver: a packet of another player's screen
  void vrPipScreenHeard(uint64_t peer, const uint8_t* data, uint32_t size);

  /// Receiver: a player gone
  void vrPipScreenForget(uint64_t peer);

  /// Receiver, once per frame before the eyes (vrNetPoseOthers): the picture uploaded, this frame's players cleared
  void vrPipRemoteNewFrame();

  /// Receiver: another player's character drawn this frame, and his Pip-Boy as his pose says
  void vrPipRemoteMark(uint64_t peer, uintptr_t actor, bool open, bool light);

  /// Around each eye's scene pass (vr_render_passes.cpp)
  void vrPipRemoteSceneBegin();
  void vrPipRemoteSceneEnd();

}
