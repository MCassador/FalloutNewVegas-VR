#pragma once

namespace dxvk {

  /**
   * 25/11 (upstream v0.20 port, 92a6b1eb3 "Skip the model loader's walk over an empty delayed queue"; d3d9.vrLoaderQueueSkip, True):
   * every frame ModelLoader::UpdateReferencesToQueue (0x00448CC0) walks the 5039 buckets of its delayed reference queue under the
   * map's lock, even when the queue holds nothing (about 3 % of the game thread in upstream's profile). Over an empty map the walk
   * only returns true ("finished"), so the call of the secondary queue callback (0x00446E62) returns that when the map's own count
   * is 0. An entry another thread adds meanwhile is taken by the next walk. Taken only when the call still reaches the game's
   * function and that function holds its original start (a plugin's rewrite wins).
   */
  void vrLoaderQueueInstall(bool on);

}
