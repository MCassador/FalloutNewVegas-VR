#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace dxvk {

  /**
   * 13/11 (user, co-op: "make an item-sharing system so I can GIVE things to him"): giving an item to another player, over
   * FNVVR's own channel (vr_net.cpp's peers; through New Vegas Co-op's connection like the rest). Two ways in:
   *
   * - Hand to hand: an inventory item held by a hand (vr_physics_grab.cpp) let go of with that hand within 25 cm of his hand
   *   (or close to his body): picked up here, then given (vrNetGiveHandoff).
   * - The room panel (vr_host_panel.cpp, VR menu Y+B > Online > "Dar item" or the panel's DAR ITEM): our inventory listed,
   *   one or all of a kind given to the player picked (vrNetGiveStart).
   *
   * The transfer is his game's yes first ("FNG1" packets, own protocol number VrGiveProtocol; an older FNVVR drops them
   * unread and the offer runs out): OFFER -> his ACCEPT (the item is known in his game) -> removed here -> COMMIT -> added
   * there -> ADDED. Nothing leaves our inventory before his ACCEPT; a COMMIT not answered (he left, 120 s) is rolled back
   * (the item added to us again). Each id is answered once (late copies get the same answer). Quest items, the Pip-Boy and
   * what is not playable are never given. Every step logged ("VR: Net: give: ...").
   */
  constexpr uint32_t VrGiveMagic    = 0x31474E46;   // "FNG1"
  constexpr uint8_t  VrGiveProtocol = 1;

  // ---- called by vr_net.cpp ----

  /// A give packet heard from \p peer (vr_net's peer id). Any thread: kept for the main loop.
  void vrNetGiveHeard(uint64_t peer, const uint8_t* data, uint32_t size);
  /// Once a turn of the game's main loop (vrNetOnMainLoop): the transfers' steps, the hand's handoff, the inventory list.
  void vrNetGiveOnMainLoop(uintptr_t player, bool loading);

  // ---- called by vr_physics_grab.cpp (the game's main thread) ----

  /// An inventory item let go of by \p hand: true when it was within reach of another player (then picked up and given
  /// on the main loop; it is let go of as usual meanwhile)
  bool vrNetGiveHandoff(uint32_t hand, const void* ref, uint32_t refId);

  // ---- called by vr_host_panel.cpp (the frame's thread) ----

  struct VrGiveItem {
    uint32_t    form     = 0;
    int32_t     count    = 0;
    bool        quest    = false;   ///< a quest item: listed, not given
    bool        equipped = false;
    std::string name;               ///< UTF-8 / the game's code page as the game has it
  };

  /// The panel's give page is open: our inventory read (and read again after a give)
  void vrNetGiveWantInventory(bool want);
  /// The last inventory read; returns its serial (0 = none yet)
  uint32_t vrNetGiveInventory(std::vector<VrGiveItem>& out);
  /// Give \p count of \p form to New Vegas Co-op's player \p coopPlayer (queued for the main loop); false: one is under way
  bool vrNetGiveStart(uint32_t coopPlayer, uint32_t form, int32_t count, const char* from);
  /// What the last give did, for the panel (Portuguese / English, upper case); returns its serial (0 = nothing yet).
  /// \p kind 0 under way, 1 done, 2 failed
  uint32_t vrNetGiveStatus(std::string& portuguese, std::string& english, int& kind);
  /// A give is under way
  bool vrNetGiveBusy();

  // ---- called by vr_stereo_renderer.cpp (the frame's thread) ----

  /// A haptic pulse asked by a give (\p hand 0 left, 1 right, 2 both); false: none waiting
  bool vrNetGiveTakePulse(int& hand, float& amplitude, float& seconds);

  // ---- defined in vr_net.cpp (its peers) ----

  /// A packet to that peer (padded off a state's length), as the rest of FNVVR's
  void     vrNetGiveSendTo(uint64_t peer, const void* data, uint32_t size);
  /// That peer is still there
  bool     vrNetGivePeerKnown(uint64_t peer);
  /// The peer of New Vegas Co-op's player \p coopPlayer (0 = none: his FNVVR not heard)
  uint64_t vrNetGivePeerOfCoop(uint32_t coopPlayer);
  /// New Vegas Co-op's player id of that peer, -1 not known
  int32_t  vrNetGiveCoopOfPeer(uint64_t peer);
  /// The other player whose hand (25 cm) or body is within \p metres of our \p hand (as the pull's reach), 0 none;
  /// \p distance how far (metres, past his hand's / body's round)
  uint64_t vrNetGivePeerNearHand(uint32_t hand, float metres, float& distance);

}
