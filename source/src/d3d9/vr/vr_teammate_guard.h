#pragma once

namespace dxvk {

  /**
   * \brief 25/10 (crash after getting out of the Titan, FalloutNV.exe+0x25FDA on an AI thread): the first of the
   *    player's teammates is checked before two of the game's AI updates use it
   *
   * The game's AI (0x79E470 and 0x79EA30, __thiscall, no arguments; entered through the check by a jump in their first
   * bytes, as the AI also calls them through pointers) takes the
   * first reference of the player's teammates (the list at PlayerCharacter + 0x5FC) and reckons its place from its
   * cell (TESObjectCELL::IsInterior read the cell's flags at 0x00110035). TitanFallout makes its Titan a teammate
   * and not one every frame by its health, and deletes it when it is destroyed: the list was left with a reference
   * whose cell was no cell. While the first teammate is not a reference in a cell, both updates are skipped.
   */
  void vrInstallTeammateGuard();

  /// 30/10: a body part slot's lookup (0x800370) skipped when its object is gone (two crashes entering V.A.T.S.)
  void vrInstallLimbSlotGuard();

  /**
   * \brief 25/10 (the crash came back: a freed teammate's type and cell still looked right): notes the classes
   *    (vtables) of the actors the game processes now; the first teammate must have one of them. Main thread.
   */
  void vrNoteActorClasses();

  /**
   * \brief 13/11 (crash 0x8D5E90 in the Vertibird, 45 s after a save's load): the followers' bark list (0x11E0098) kept
   *    an entry whose actor was freed (a run-time teammate: the BT, a co-op stand-in); such an entry's actor is nought
   *    before the game's bark update (0x8D5BC0, called at 0x96D8F6). d3d9.vrFollowerBarkGuard (True).
   */
  void vrInstallFollowerBarkGuard(bool enabled);

  /**
   * \brief 13/11 (crash 0x4596D3 loading a save in the Online instance, 3 times): a save written with uGridsToLoad 9
   *    loaded with 7 (d3d9.vrCoopGrids 7): the save's grid loader (0x4595E0) asks GridCellArray::Get (0x4BA490) for
   *    cells past the grid, gets null and reads through it. The call at 0x4596CE is answered with an empty slot then
   *    (the save's ref id is still read, the stream stays in step). d3d9.vrGridLoadGuard (True).
   */
  void vrInstallGridLoadGuard(bool enabled);

  /**
   * \brief 13/11 (the friend's crash in co-op, riding in the user's Vertibird, 0.5 s after his Pip-Boy closed: EIP
   *    0x49465245, NVCoop's log): the game's task queue (TaskQueueInterface::ProcessQueuedTask 0x87B990, task 31) ran a
   *    queued SetAngle (0x1009) whose form id now named a TESObjectWEAP (vtable 0x0102C51C), not a reference, and called
   *    its vtable + 0x1D0. The queue holds form ids, not pointers, and is not run while the AI is on one thread (the live
   *    Pip-Boy's d3d9.vrLivePipBoyOneAiThread): a reference freed meanwhile and its id taken by a created form (NVCoop /
   *    JIP TempCloneForm weapons) crashed it. The id's lookup at 0x87BA88 answers null unless it is a reference (the
   *    game then skips the task). d3d9.vrQueuedTaskGuard (True); log `Queued task guard:`.
   */
  void vrInstallQueuedTaskGuard(bool enabled);

  /**
   * \brief 13/11 20:24 (crash after leaving the Vertibird, AI thread: Projectile::Update 0x9BECC0 called the vtable + 0x100
   *    of the projectile's shooter (+0xFC), freed): before Projectile::ProcessMovement (0x9BEC10, called at 0x96DC6C and
   *    0x8C92AD) a shooter that is no longer a reference is nought. d3d9.vrProjectileShooterGuard (True); log `Projectile guard:`.
   */
  void vrInstallProjectileShooterGuard(bool enabled);

}
