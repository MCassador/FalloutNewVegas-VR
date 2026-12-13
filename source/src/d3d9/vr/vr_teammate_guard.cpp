#include <cstdint>
#include <cstring>

#include <windows.h>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_game_memory.h"
#include "vr_teammate_guard.h"

namespace dxvk {

  namespace {

    constexpr uintptr_t Player             = 0x011DEA3C;
    constexpr uintptr_t PlayerTeammates    = 0x5FC;
    constexpr uintptr_t TeammateUpdate     = 0x0079E470;
    constexpr uintptr_t TeammateAiUpdate     = 0x0079EA30;
    constexpr uintptr_t FormType           = 0x04;
    constexpr uintptr_t RefCell            = 0x40;
    constexpr uint8_t   TypeReference      = 0x3A;
    constexpr uint8_t   TypeActor          = 0x3B;
    constexpr uint8_t   TypeCreature       = 0x3C;
    constexpr uint8_t   TypeCell           = 0x39;

    using UpdateFn = void (__fastcall*)(void* self, void* unused);

    volatile long g_skips  = 0;
    bool          g_logged = false;

    // The classes of the actors processed (Character, Creature and the like), noted on the main thread
    constexpr uint32_t   MaxClasses  = 16;
    volatile uintptr_t   g_classes[MaxClasses] = { };
    volatile long        g_classCount = 0;
    constexpr uintptr_t  ProcessActors  = 0x011E0E88;
    constexpr uintptr_t  ProcessHighEnd = 0x011E0EA4;
    constexpr uintptr_t  ImageStart     = 0x00400000;
    constexpr uintptr_t  ImageEnd       = 0x01300000;

    bool knownClass(uintptr_t vtable) {
      long count = g_classCount;

      // Before any is noted, the class is only checked to be the executable's
      if (!count)
        return vtable >= ImageStart && vtable < ImageEnd;

      for (long i = 0; i < count && i < long(MaxClasses); i++) {
        if (g_classes[i] == vtable)
          return true;
      }

      return false;
    }

    template<typename T>
    T read(uintptr_t address) {
      return *reinterpret_cast<const T*>(address);
    }

    // The first teammate is none, or a reference whose cell is none or a cell
    bool firstTeammateSound() {
      if (!VrGameMemory::readable(Player, sizeof(uintptr_t)))
        return true;

      uintptr_t player = read<uintptr_t>(Player);

      if (!player || !VrGameMemory::readable(player + PlayerTeammates, sizeof(uintptr_t)))
        return true;

      uintptr_t first = read<uintptr_t>(player + PlayerTeammates);

      if (!first)
        return true;

      if (!VrGameMemory::readable(first, RefCell + sizeof(uintptr_t)))
        return false;

      uint8_t type = read<uint8_t>(first + FormType);

      if (type != TypeReference && type != TypeActor && type != TypeCreature)
        return false;

      // A freed one's first word is the heap's: not an actor's class
      if (!knownClass(read<uintptr_t>(first)))
        return false;

      // 25/10 (the crash came back a third time, the cell read 0xA4): without a parent cell the game asks the
      // reference for its persistent cell instead (TESChildCell, at +0x18), which a stale one answers with anything:
      // a teammate without a parent cell is not used either
      uintptr_t cell = read<uintptr_t>(first + RefCell);
      return cell && VrGameMemory::readable(cell, 0x30) && read<uint8_t>(cell + FormType) == TypeCell;
    }

    void skipped() {
      if (InterlockedIncrement(&g_skips) <= 3)
        Logger::warn("VR: The player's first teammate is not a reference in a cell, the game's teammate update is skipped");
    }

    // 25/10 (the crash came through anyway: the AI calls them through pointers too, not only at the call sites): the
    // functions themselves are entered through the check. Their first 5 bytes (push ebp / mov ebp, esp / push -1)
    // become a jump to the hook; each one's trampoline runs those 5 bytes and jumps back after them.
    constexpr uint8_t Prologue[5] = { 0x55, 0x8B, 0xEC, 0x6A, 0xFF };

    UpdateFn g_updateOriginal   = nullptr;
    UpdateFn g_aiUpdateOriginal = nullptr;

    // 25/10 (the crash came through the check at the functions' start: the teammate is freed between the check and
    // its use): the update runs guarded on its thread; an access violation inside it goes back to the hook, which
    // gives up that update (as the New Vegas Anti Crash does), the exception chain put back as it was
    struct Guarded {
      void*    jump[5];
      uint32_t exceptionChain;
    };

    __thread Guarded* t_guarded = nullptr;
    volatile long     g_recovered = 0;

    uint32_t exceptionChain() {
      uint32_t value;
      asm volatile("movl %%fs:0, %0" : "=r"(value));
      return value;
    }

    void setExceptionChain(uint32_t value) {
      asm volatile("movl %0, %%fs:0" : : "r"(value) : "memory");
    }

    // Where the faulting thread is sent: back into the hook's frame
    void __attribute__((noreturn)) recoverGuarded() {
      __builtin_longjmp(t_guarded->jump, 1);
    }

    LONG WINAPI guardHandler(EXCEPTION_POINTERS* info) {
      if (!t_guarded || !info || !info->ExceptionRecord || !info->ContextRecord
       || info->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION)
        return EXCEPTION_CONTINUE_SEARCH;

      if (InterlockedIncrement(&g_recovered) <= 5)
        Logger::warn(str::format("VR: The game's teammate update read freed memory at 0x", std::hex,
          uintptr_t(info->ExceptionRecord->ExceptionAddress), ", that update is given up instead of crashing"));

      info->ContextRecord->Eip = reinterpret_cast<DWORD>(&recoverGuarded);
      return EXCEPTION_CONTINUE_EXECUTION;
    }

    void runGuarded(UpdateFn original, void* self, void* unused) {
      Guarded guarded;
      guarded.exceptionChain = exceptionChain();

      if (__builtin_setjmp(guarded.jump) == 0) {
        t_guarded = &guarded;
        original(self, unused);
        t_guarded = nullptr;
      } else {
        t_guarded = nullptr;
        setExceptionChain(guarded.exceptionChain);
      }
    }

    void __fastcall __attribute__((noinline)) teammateUpdateHook(void* self, void* unused) {
      if (firstTeammateSound())
        runGuarded(g_updateOriginal, self, unused);
      else
        skipped();
    }

    void __fastcall __attribute__((noinline)) teammateAiUpdateHook(void* self, void* unused) {
      if (firstTeammateSound())
        runGuarded(g_aiUpdateOriginal, self, unused);
      else
        skipped();
    }

    // The trampoline and the jump into the hook; false if the function does not start as expected
    bool detour(uintptr_t function, const void* hook, UpdateFn& original) {
      if (!VrGameMemory::matchesExact(function, Prologue, sizeof(Prologue)))
        return false;

      auto* trampoline = static_cast<uint8_t*>(VirtualAlloc(nullptr, 16, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));

      if (!trampoline)
        return false;

      std::memcpy(trampoline, Prologue, sizeof(Prologue));
      trampoline[5] = 0xE9;
      int32_t back = int32_t(function + sizeof(Prologue) - (reinterpret_cast<uintptr_t>(trampoline) + 10));
      std::memcpy(trampoline + 6, &back, 4);
      FlushInstructionCache(GetCurrentProcess(), trampoline, 16);

      DWORD protection = 0;

      if (!VirtualProtect(reinterpret_cast<void*>(function), sizeof(Prologue), PAGE_EXECUTE_READWRITE, &protection))
        return false;

      uint8_t jump[5] = { 0xE9 };
      int32_t to = int32_t(reinterpret_cast<uintptr_t>(hook) - (function + 5));
      std::memcpy(jump + 1, &to, 4);
      original = reinterpret_cast<UpdateFn>(trampoline);
      std::memcpy(reinterpret_cast<void*>(function), jump, sizeof(jump));
      VirtualProtect(reinterpret_cast<void*>(function), sizeof(Prologue), protection, &protection);
      FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(function), sizeof(Prologue));
      return true;
    }

  }


  void vrNoteActorClasses() {
    if (!VrGameMemory::readable(ProcessActors, sizeof(uintptr_t)) || !VrGameMemory::readable(ProcessHighEnd, sizeof(uint32_t)))
      return;

    auto actors = read<const uintptr_t*>(ProcessActors);
    uint32_t end = read<uint32_t>(ProcessHighEnd);

    if (!actors || end > 4096)
      return;

    for (uint32_t i = 0; i < end; i++) {
      uintptr_t actor = actors[i];

      if (!actor || !VrGameMemory::readable(actor, sizeof(uintptr_t)))
        continue;

      uintptr_t vtable = read<uintptr_t>(actor);

      if (vtable < ImageStart || vtable >= ImageEnd)
        continue;

      long count = g_classCount;
      bool known = false;

      for (long k = 0; k < count; k++)
        known = known || g_classes[k] == vtable;

      if (!known && count < long(MaxClasses)) {
        g_classes[count] = vtable;
        InterlockedIncrement(&g_classCount);
        Logger::info(str::format("VR: Actor class 0x", std::hex, vtable, " noted for the teammate check"));
      }
    }
  }


  namespace {
    // 30/10 (two crashes entering V.A.T.S. right after heavy blows knocked people down, 0xC4EE23 / 0xC4EE26): the
    // update at 0x800370 looks each of 16 body part slots (+0x16C) up with 0xC4EDF0, which calls through the slot's
    // first object's table (+0x1C); that object was gone (unmapped, or nought). The lookup is skipped as for an
    // empty slot then.
    constexpr uintptr_t LimbSlotLookupSite = 0x0080051D;
    constexpr uintptr_t LimbSlotLookup     = 0x00C4EDF0;
    volatile LONG g_limbSlotSkips = 0;

    bool __thiscall limbSlotLookup(void* slot, void* key, uint32_t flag) {
      auto s = reinterpret_cast<uintptr_t>(slot);
      uintptr_t first  = s && VrGameMemory::readable(s, 4) ? *reinterpret_cast<const uintptr_t*>(s) : 0;
      uintptr_t table  = first && VrGameMemory::readable(first, 4) ? *reinterpret_cast<const uintptr_t*>(first) : 0;

      if (!table || !VrGameMemory::readable(table + 0x1C, 4) || !*reinterpret_cast<const uintptr_t*>(table + 0x1C)) {
        if (InterlockedIncrement(&g_limbSlotSkips) <= 10)
          Logger::warn(str::format("VR: A body part slot whose object is gone was skipped (it would have crashed the game), slot 0x",
            std::hex, s, " object 0x", first));

        return false;
      }

      return reinterpret_cast<bool (__thiscall*)(void*, void*, uint32_t)>(LimbSlotLookup)(slot, key, flag);
    }
  }


  void vrInstallLimbSlotGuard() {
    static bool installed = false;

    if (installed)
      return;

    installed = true;

    if (VrGameMemory::redirectCall(LimbSlotLookupSite, LimbSlotLookup, reinterpret_cast<const void*>(&limbSlotLookup)))
      Logger::info("VR: Body part slots are checked before the game looks them up (the V.A.T.S. crash)");
    else
      Logger::warn("VR: The body part slots' lookup was not found where expected, it is not checked");
  }


  void vrInstallTeammateGuard() {
    if (g_logged)
      return;

    g_logged = true;

    // First of the handlers, before the crash log's
    AddVectoredExceptionHandler(1, &guardHandler);

    bool first  = detour(TeammateUpdate, reinterpret_cast<const void*>(&teammateUpdateHook), g_updateOriginal);
    bool second = detour(TeammateAiUpdate, reinterpret_cast<const void*>(&teammateAiUpdateHook), g_aiUpdateOriginal);

    if (first && second)
      Logger::info("VR: The player's first teammate is checked before the game's AI uses it");
    else
      Logger::warn("VR: The game's teammate updates were not found where expected, they are not checked");
  }


  namespace {
    // 13/11 (crash in the Vertibird with the Pip-Boy open, 45 s after loading a save, FalloutNV.exe+0x4D5E90 reading 0xC):
    // the followers' barks (BarkPlaybackEntry::UpdateBarks 0x8D5BC0, called once a frame by ProcessLists at 0x96D8F6) walk
    // the list at 0x11E0098 ({entry, next}; entry = {actor, type, start, end}) and read each actor's health through its
    // ActorValueOwner (+0xA4). Nothing empties that list on a load or when an actor is deleted: a teammate made at run time
    // (0xFF id: TitanFallout's BT, the co-op's stand-ins) hurt before the load stays in it, freed. Its +0xA4 was nought.
    // Before the game's walk, an entry whose actor is no longer the live form of its own id gets its actor nought (the game
    // skips such an entry). d3d9.vrFollowerBarkGuard = False leaves the game's walk as it is.
    constexpr uintptr_t BarkUpdateSite   = 0x0096D8F6;
    constexpr uintptr_t BarkUpdate       = 0x008D5BC0;
    constexpr uintptr_t BarkList         = 0x011E0098;
    constexpr uintptr_t LookupFormById   = 0x004839C0;
    constexpr uint8_t   LookupFormByIdPrologue[] = { 0x55, 0x8B, 0xEC, 0x51, 0xC7, 0x45, 0xFC, 0x00, 0x00, 0x00, 0x00 };
    constexpr uintptr_t ActorValueOwner  = 0xA4;
    constexpr uintptr_t FormId           = 0x0C;

    volatile LONG g_barkDrops = 0;
    uint32_t      g_barkWalks = 0;

    bool liveActor(uintptr_t actor, uint32_t& id) {
      id = 0;

      if (!VrGameMemory::readable(actor, ActorValueOwner + 4))
        return false;

      uintptr_t vtable = read<uintptr_t>(actor);
      uintptr_t owner  = read<uintptr_t>(actor + ActorValueOwner);
      id = read<uint32_t>(actor + FormId);

      if (vtable < ImageStart || vtable >= ImageEnd || owner < ImageStart || owner >= ImageEnd || !id)
        return false;

      // The form of its id must be this very actor (a freed one is gone from the game's form map)
      return reinterpret_cast<uintptr_t (__cdecl*)(uint32_t)>(LookupFormById)(id) == actor;
    }

    void __cdecl barkUpdateHook() {
      uintptr_t node = BarkList;
      uint32_t  walked = 0;

      while (node && walked++ < 256 && VrGameMemory::readable(node, 8)) {
        uintptr_t entry = read<uintptr_t>(node);

        if (entry && VrGameMemory::readable(entry, 16)) {
          uintptr_t actor = read<uintptr_t>(entry);
          uint32_t  id = 0;

          if (actor && !liveActor(actor, id)) {
            *reinterpret_cast<uintptr_t*>(entry) = 0;

            if (InterlockedIncrement(&g_barkDrops) <= 10)
              Logger::warn(str::format("VR: Follower barks: an entry's actor is gone (0x", std::hex, actor, ", id read 0x", id,
                ", bark type ", std::dec, read<uint32_t>(entry + 4), "): left out of the game's bark update (it would have crashed it)"));
          }
        }

        node = read<uintptr_t>(node + 4);
      }

      if (++g_barkWalks == 1)
        Logger::info("VR: Follower barks: the bark list is checked for gone actors before the game's update (first walk)");

      reinterpret_cast<void (__cdecl*)()>(BarkUpdate)();
    }
  }


  void vrInstallFollowerBarkGuard(bool enabled) {
    static bool installed = false;

    if (installed)
      return;

    installed = true;

    if (!enabled) {
      Logger::info("VR: Follower barks: not checked (d3d9.vrFollowerBarkGuard = False)");
      return;
    }

    // 13/11 (11:48 log: matchesExact refused it, another plugin rewrites LookupFormByID): only called, so matches() (as vr_weapon_hand)
    if (!VrGameMemory::matches(LookupFormById, LookupFormByIdPrologue, sizeof(LookupFormByIdPrologue))) {
      Logger::warn("VR: Follower barks: the game's form lookup was not found where expected, the bark list is not checked");
      return;
    }

    if (VrGameMemory::redirectCall(BarkUpdateSite, BarkUpdate, reinterpret_cast<const void*>(&barkUpdateHook)))
      Logger::info("VR: Follower barks: the list's actors are checked before the game's update (a freed teammate crashed it, d3d9.vrFollowerBarkGuard)");
    else
      Logger::warn("VR: Follower barks: the game's call to the bark update was not found where expected (another plugin?), not checked");
  }


  namespace {

    constexpr uintptr_t GridCellGet     = 0x004BA490;   // GridCellArray::Get(x, y), thiscall, null past the grid
    constexpr uintptr_t GridLoadGetSite = 0x004596CE;   // in the save's grid loader 0x4595E0, then mov eax,[eax]

    uintptr_t     g_emptyGridSlot = 0;
    volatile long g_gridMisses    = 0;

    void* __fastcall gridLoadGetHook(void* grid, void* /* edx */, uint32_t x, uint32_t y) {
      auto get = reinterpret_cast<void* (__fastcall*)(void*, void*, uint32_t, uint32_t)>(GridCellGet);
      void* slot = get(grid, nullptr, x, y);

      if (slot)
        return slot;

      g_emptyGridSlot = 0;

      if (InterlockedIncrement(&g_gridMisses) == 1)
        Logger::warn(str::format("VR: Grid load guard: the save holds a larger cell grid than the game's (cell ", x, ",", y,
          " past it; saved with a higher uGridsToLoad): the cells outside are skipped instead of crashing"));

      return &g_emptyGridSlot;
    }

  }


  void vrInstallGridLoadGuard(bool enabled) {
    static bool installed = false;

    if (installed)
      return;

    installed = true;

    if (!enabled) {
      Logger::info("VR: Grid load guard: off (d3d9.vrGridLoadGuard = False)");
      return;
    }

    if (VrGameMemory::redirectCall(GridLoadGetSite, GridCellGet, reinterpret_cast<const void*>(&gridLoadGetHook)))
      Logger::info("VR: Grid load guard: saves with a larger cell grid (uGridsToLoad) load (d3d9.vrGridLoadGuard)");
    else
      Logger::warn("VR: Grid load guard: the game's call was not found where expected (another plugin?), not installed");
  }


  namespace {

    // TaskQueueInterface::ProcessQueuedTask (0x87B990), task 31: a script's SetPos / SetAngle / SetScale / MoveTo...
    // queued with the reference's form id (Cmd_SetAngle_Execute 0x5C09C0 queues it while iNumHWThreads > 1), the id
    // looked up when the queue runs (the main loop's 0x870610, only while iNumHWThreads > 1)
    constexpr uintptr_t QueuedTaskLookupSite = 0x0087BA88;
    constexpr uintptr_t QueuedTaskLookup     = 0x004839C0;
    constexpr uintptr_t AiThreadsSetting     = 0x011C3EA8;

    volatile long g_queuedTaskSkips = 0;
    volatile long g_queuedTaskLooks = 0;

    uintptr_t __cdecl queuedTaskFormHook(uint32_t id) {
      uintptr_t form = reinterpret_cast<uintptr_t (__cdecl*)(uint32_t)>(QueuedTaskLookup)(id);

      if (InterlockedIncrement(&g_queuedTaskLooks) == 1)
        Logger::info("VR: Queued task guard: the game's queued script moves (SetPos/SetAngle by form id) are checked (first one seen)");

      if (!form)
        return 0;

      // A reference (REFR, ACHR, ACRE, the projectiles 0x3D-0x40, 0x69) with the executable's vtable; anything else under
      // that id (a freed reference's id reused by a created base form) is skipped as a gone reference
      uintptr_t vtable = VrGameMemory::readable(form, 8) ? read<uintptr_t>(form) : 0;
      uint8_t   type   = vtable ? read<uint8_t>(form + FormType) : 0;

      if (vtable >= ImageStart && vtable < ImageEnd && ((type >= TypeReference && type <= 0x40) || type == 0x69))
        return form;

      long skips = InterlockedIncrement(&g_queuedTaskSkips);

      if (skips <= 20 || (skips % 100) == 0)
        Logger::warn(str::format("VR: Queued task guard: a queued script move for form 0x", std::hex, id, " found no reference (form type 0x",
          uint32_t(type), ", vtable 0x", vtable, std::dec, "; the AI threads setting ", read<int32_t>(AiThreadsSetting),
          "): skipped (", skips, " so far; a gone reference's id taken by a new form, as the 13/11 crash's weapon)"));

      return 0;
    }

  }


  void vrInstallQueuedTaskGuard(bool enabled) {
    static bool installed = false;

    if (installed)
      return;

    installed = true;

    if (!enabled) {
      Logger::info("VR: Queued task guard: off (d3d9.vrQueuedTaskGuard = False)");
      return;
    }

    if (VrGameMemory::redirectCall(QueuedTaskLookupSite, QueuedTaskLookup, reinterpret_cast<const void*>(&queuedTaskFormHook)))
      Logger::info("VR: Queued task guard: a queued SetPos/SetAngle whose form id is no longer a reference is skipped (d3d9.vrQueuedTaskGuard)");
    else
      Logger::warn("VR: Queued task guard: the game's call was not found where expected (another plugin?), not installed");
  }


  namespace {
    // 13/11 20:24 (crash after leaving the Vertibird, AI thread 2: ProcessLists 0x96DB30 -> Projectile::ProcessMovement
    // 0x9BEC10 -> Projectile::Update 0x9BECC0, at 0x9BEE12 `call [vtable+0x100]` of the projectile's shooter (+0xFC, read by
    // 0x874480): the shooter was freed, its "vtable" 0x411B0DD0 on the heap, the call went to 0xC788B868). Before each
    // projectile's movement, a shooter that is no longer a reference (unreadable, table outside the executable, not a
    // reference's type) is nought; the game takes a projectile without a shooter (a trap's). d3d9.vrProjectileShooterGuard.
    constexpr uintptr_t ProjectileMove        = 0x009BEC10;
    constexpr uintptr_t ProjectileMoveSites[] = { 0x0096DC6C, 0x008C92AD };
    constexpr uintptr_t ProjectileShooter     = 0xFC;
    volatile LONG g_shooterDrops = 0;

    void __thiscall projectileMoveHook(void* projectile, float delta) {
      auto p = reinterpret_cast<uintptr_t>(projectile);

      if (p && VrGameMemory::readable(p + ProjectileShooter, 4)) {
        uintptr_t shooter = read<uintptr_t>(p + ProjectileShooter);

        if (shooter) {
          bool ok = VrGameMemory::readable(shooter, 8);
          uintptr_t vtable = ok ? read<uintptr_t>(shooter) : 0;
          uint8_t   type   = ok ? read<uint8_t>(shooter + FormType) : 0;
          ok = ok && vtable >= ImageStart && vtable < ImageEnd && (type == TypeReference || type == TypeActor || type == TypeCreature);

          if (!ok) {
            *reinterpret_cast<uintptr_t*>(p + ProjectileShooter) = 0;

            if (InterlockedIncrement(&g_shooterDrops) <= 10)
              Logger::warn(str::format("VR: Projectile guard: a projectile's shooter is gone (projectile 0x", std::hex, p, ", shooter 0x", shooter,
                ", its table 0x", vtable, ", type 0x", uint32_t(type), "): shooter taken off (it would have crashed the game)"));
          }
        }
      }

      reinterpret_cast<void (__thiscall*)(void*, float)>(ProjectileMove)(projectile, delta);
    }
  }


  void vrInstallProjectileShooterGuard(bool enabled) {
    static bool installed = false;

    if (installed)
      return;

    installed = true;

    if (!enabled) {
      Logger::info("VR: Projectile guard: off (d3d9.vrProjectileShooterGuard = False)");
      return;
    }

    uint32_t done = 0;

    for (uintptr_t site : ProjectileMoveSites)
      done += VrGameMemory::redirectCall(site, ProjectileMove, reinterpret_cast<const void*>(&projectileMoveHook)) ? 1 : 0;

    if (done)
      Logger::info(str::format("VR: Projectile guard: a projectile whose shooter is gone has it taken off before it moves (", done,
        " of 2 calls; d3d9.vrProjectileShooterGuard)"));
    else
      Logger::warn("VR: Projectile guard: the game's calls were not found where expected (another plugin?), not installed");
  }

}
