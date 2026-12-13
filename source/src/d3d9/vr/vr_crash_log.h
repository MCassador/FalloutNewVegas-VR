#pragma once

#include <cstdint>

namespace dxvk {

  /**
   * \brief Writes what is known of a crash to <game>\fnvvr_crash.log
   *
   * 25/10 (the game crashed twice after a load and getting out of the Titan, with nothing in its log past the last
   * line): on an exception nobody handles, the code, the address (as module + offset), the registers and the values
   * on the stack that point into a loaded module's code (the calls it came through) are appended to the file, which
   * is flushed at once. The handler that was there before is called after it.
   */
  void vrInstallCrashLog();

  /// 04/12 (user: the crash 01:12:15 at 0x005E0F16 proved it): ScriptRunManager::InitActionList takes the game's run counter as Run
  /// does (the shared runner only when it gives 1, else a runner of its own); d3d9.vrScriptRunnerGuard (default True)
  void vrScriptRunnerGuardConfigure(bool on);

  /// 04/12 (crash 19:19:05 at 0x009F8099, fnv-re\crash-0x9F8099.md): HighProcess::ProcessObserveCombat first hands a spectator's dead threat
  /// actors to the game's own SpectatorPackage::HandleDeletedActor (the game cleans them only when the spectator package is current);
  /// d3d9.vrSpectatorGuard (default True). Installs the vtable hook (once) when on
  void vrSpectatorGuardConfigure(bool on);

  /// 05/12 (crash 01:06:45 at NewVegasDrivables.dll+0x343B18, fnv-re\crash-drivables-343B18.md): the mod's two lookups of its canopy node
  /// "DrvChuteCanopy" (ReleaseParachute, SpliceCanopy) search the scene only, and a stale entry for it in the skeleton's animation palette
  /// is replaced; only with the mod loaded and its exact bytes (looked for again every 120 frames until it is); d3d9.vrDrivablesChuteGuard
  /// (default True)
  void vrDrivablesChuteGuardConfigure(bool on);

  /// 05/12 (crash 01:53:52 at 0x00B70975, fnv-re\crash-B70975.md): a light given to BSShaderLightingProperty::SetLight1x2x that is not readable,
  /// not a ShadowSceneLight or without its NiLight is given as NULL (the game's own no-light path); its two calls redirected after a byte check;
  /// d3d9.vrStaleLightGuard (default True)
  void vrStaleLightGuardConfigure(bool on);

  /// 05/12 (perf-0512): the guard's readability test, each light once a frame by ReadProcessMemory (True) or VirtualQuery with 4 regions
  /// cached a frame (False, as before); d3d9.vrStaleLightFastCheck (default True); line 'VR: Stale light guard over N frames' either way
  void vrStaleLightFastCheckConfigure(bool on);

  /**
   * \brief 26/10 (the game froze after a menu, nothing in any log): the game's thread draws a frame
   *
   * Called once a frame by it. Not called for 10 s (again at 30 s), where that thread is (its registers and the code
   * its stack points into, copied while it is held a moment) is appended to fnvvr_crash.log as a hang.
   */
  void vrHangWatchFrame();

  /// 07/12 (perf0712: the game gone at 13:10:07 with no record anywhere): an end through ExitProcess / exit() written to fnvvr_crash.log
  /// with the calling thread's calls (d3d9.vrExitRecord, default True); N KB of the game thread's stack kept by SetThreadStackGuarantee
  /// so a stack overflow's crash record can be written (d3d9.vrStackGuaranteeKb, default 64; 0 = the system's own, as before)
  void vrExitWatchConfigure(bool record, int32_t stackGuaranteeKb);

  /**
   * \brief 09/11 (user, after crashes nothing pointed at: "put in a debug, a log"): what the FNVVR is about to do, kept in a ring of the
   *        last 48 with the frame and the time, and written with every crash and hang into fnvvr_crash.log
   */
  void vrCrashTrace(const char* what, const char* detail = nullptr);

  /// 30/11: the own car's physics call about to run (a ray, a SetPos) / done: one slot, printed with every crash (inside it or not)
  void vrCrashPhysicsBegin(const char* text);
  void vrCrashPhysicsEnd();

  // 22/11: our NVSE script calls, entered / left (the crash log says if a crash came inside one, and lists the last 16)
  void vrCrashScriptEnter(const char* text);
  void vrCrashScriptLeave();

  /// 04/12 (a crash in Havok's heap, a ragdoll freed by a cell unload, nothing telling whether we had touched one): FNVVR about to make,
  /// remove, move or change the motion of a Havok body or a ragdoll, or to push an actor; `what` a string literal (its pointer is the
  /// place), the reference's form id (0 = none). The last 32 written with every crash and hang
  void vrCrashHavokTouch(const char* what, uint32_t formId);

  /// 05/12 (perf-0512 round 2b): one of FNVVR's own Havok bodies (slot 0-15; body 0 = gone; what = a static text), set when it is made or
  /// moved; a crash record inside Havok prints each with its motion type and how long ago it was moved (the own cars' riding boxes:
  /// vr_own_car.cpp, where c.colHk is set and moved)
  void vrCrashHavokBody(uint32_t slot, uintptr_t body, uint32_t formId, const char* what);

  /// 05/12 (perf-0512 round 2c): a Havok body FNVVR changed (motion type, collision on/off, re-filed) or took out of its world, its
  /// hkpRigidBody pointer kept in a ring of 64 (what = a static text); a crash record inside Havok prints the ring and marks a match
  /// with the moved agent entry's bodies. Any thread; a few stores
  void vrCrashHavokBodyEvent(uintptr_t body, uint32_t formId, const char* what);

  /// 06/12 (crash 01:15:15 at 0x0084E3AA, fnv-re\crash-0612-44e3aa.md: BGSSaveLoadGame::CheckInitialData met a plain reference FF0013D5 with
  /// no base, the id right after the first loaded save's last created one): the game's own temporary reference for the inventories' item
  /// scripts (InventoryChanges, pointer at 0x011C6444, made once with the next created id, its base set back to NULL after each use, never
  /// renumbered by a load) and the data handler's next created id, logged at a load's start (true) and end (false) as 'VR: Load ids: ...'
  /// and kept for the crash record, which prints them with the reference now and says if it is a register's form. Diagnostic only
  void vrLoadIdsNote(bool start);

  /// 06/12 (crash 02:46:54 at 0x00DD80E5, fnv-re\crash-0612-9d80e5.md: Havok's heap broken): FNVVR about to write into a game projectile
  /// (`what` a string literal); kept per pointer (its id then, how many, first / last time), the last 32, printed with every crash and hang
  /// with the id found there NOW (another object there = the write may have gone into freed memory). Any thread
  void vrCrashProjectileWrite(const char* what, uintptr_t projectile, uint32_t formId);

  /// 06/12 (crash 19:10:48 at 0x00D5FDC8, fnv-re\crash-0612-95fdc8.md: Havok's free list of 128-byte blocks with a link overwritten EARLIER):
  /// d3d9.vrHavokHeapWatch (default True, reads only); vrHavokHeapWatch walks Havok's shared free lists (under their lock) and the calling
  /// thread's cache, called on the game's main loop (its start, after each FNVVR job, its end) and around our car's MoveRefToNewSpace;
  /// the first broken link is logged ('VR: Havok heap BROKEN') with the last clean check (when it broke) and recorded in fnvvr_crash.log
  void vrHavokHeapWatchConfigure(bool on);
  /// 07/12 (crash 17:39:24 at 0x00D2C5DA, fnv-re\crash-0712-d2c5da.md: the game thread's 2048-byte row, head 0x1D): d3d9.vrHavokHeapWatchLarge
  /// (default True, reads only): the thread cache's rows over 640 bytes walked too, and a Havok heap crash lists the thread memory's rows
  void vrHavokHeapWatchLargeConfigure(bool on);
  void vrHavokHeapWatch(const char* phase, const char* detail = nullptr);

}
