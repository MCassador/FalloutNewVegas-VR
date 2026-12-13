#include <cstring>
#include "../../util/log/log.h"

#include "../../util/util_string.h"
#include "vr_power_armor.h"
#include "vr_game_addresses.h"
#include "vr_game_memory.h"
#include "vr_holster.h"
#include "vr_weapon_drawn.h"
#include "vr_nvse.h"
#include "vr_nvcoop_bridge.h"
#include <atomic>
#include <string>

namespace dxvk {

  namespace {

    using GetGroupActionFn = uint32_t (__fastcall*)(uint8_t* animData, void* unused, int32_t section);
    using SetWantDrawnFn   = void (__fastcall*)(uint8_t* actor, void* unused, bool drawn);
    using GetWantDrawnFn   = bool (__fastcall*)(uint8_t* actor, void* unused);
    using SitStateFn       = int32_t (__fastcall*)(uint8_t* actor, void* unused);
    using WeaponEntryFn    = uint8_t* (__fastcall*)(uint8_t* process, void* unused);
    using PickUpSoundFn    = void (__fastcall*)(uint8_t* actor, void* unused, const uint8_t* item,
      uint32_t pickUp, uint32_t use);

    VrWeaponDrawn* g_weaponDrawn = nullptr;

    template<typename T>
    T field(const uint8_t* object, uintptr_t offset) {
      return *reinterpret_cast<const T*>(object + offset);
    }

    template<typename Fn>
    Fn virtualFunction(const uint8_t* object, uintptr_t slot) {
      auto vtable = field<const uint8_t*>(object, 0);
      return reinterpret_cast<Fn>(field<uintptr_t>(vtable, slot));
    }

    uint8_t* player() {
      return *reinterpret_cast<uint8_t* const*>(VrGame::Player);
    }

    // 06/11 (user, MODWVR's "6 years later": crash 0xC00000FD, the stack: 0x009154B0 -> 0x0088C830 -> 0x007FA990 over and
    // over): a script's outfit change covering the Pip-Boy's slot; the queue held away while the Pip-Boy is updated, so
    // that it is not run again from inside itself, and put back for its own loop to go on
    void __fastcall equipPipBoyUpdateHook(uint8_t* manager, void* unused) {
      auto     update  = reinterpret_cast<void (__fastcall*)(uint8_t*, void*)>(VrGame::PipBoyEquipUpdate);
      uint8_t* actor   = player();
      uint8_t* process = actor ? field<uint8_t*>(actor, VrGame::ActorProcess) : nullptr;

      if (!process) {
        update(manager, unused);
        return;
      }

      void** list = reinterpret_cast<void**>(process + VrGame::ProcessQueuedItemsList);
      void*  kept = *list;
      *list = nullptr;
      update(manager, unused);

      static bool logged = false;

      if (kept && !logged) {
        Logger::info(*list ? "VR: An outfit change from the item queue updated the Pip-Boy: the queue held away meanwhile (something queued during it is dropped)"
                           : "VR: An outfit change from the item queue updated the Pip-Boy: the queue held away meanwhile");
        logged = true;
      }

      *list = kept;
    }

  }


  VrWeaponDrawn::~VrWeaponDrawn() {
    // The patched calls stay in place and fall through to the game's functions
    g_weaponDrawn = nullptr;
  }


  std::unique_ptr<VrWeaponDrawn> VrWeaponDrawn::install() {
    if (g_weaponDrawn)
      return nullptr;

    // Everything is checked before anything is patched, so that the game
    // never keeps only part of the behaviour
    bool found = VrGameMemory::callsTo(VrGame::EquipWaitCallSite, VrGame::AnimGetGroupAction)
      && VrGameMemory::callsTo(VrGame::HolsterInputCallSite, VrGame::SetWantWeaponDrawn)
      && VrGameMemory::matches(VrGame::SetWantWeaponDrawn,
        VrGame::SetWantWeaponDrawnPrologue, sizeof(VrGame::SetWantWeaponDrawnPrologue))
      && VrGameMemory::matches(VrGame::GetWantWeaponDrawn,
        VrGame::GetWantWeaponDrawnPrologue, sizeof(VrGame::GetWantWeaponDrawnPrologue))
      && VrGameMemory::matches(VrGame::PlayPickUpSound,
        VrGame::PlayPickUpSoundPrologue, sizeof(VrGame::PlayPickUpSoundPrologue));

    found = found
      && VrGameMemory::redirectCall(VrGame::EquipWaitCallSite, VrGame::AnimGetGroupAction,
        reinterpret_cast<const void*>(&VrWeaponDrawn::equipWaitHook))
      && VrGameMemory::redirectCall(VrGame::HolsterInputCallSite, VrGame::SetWantWeaponDrawn,
        reinterpret_cast<const void*>(&VrWeaponDrawn::holsterInputHook));

    if (!found)
      return nullptr;

    if (!VrGameMemory::callsTo(VrGame::EquipPipBoyUpdateCallSite, VrGame::PipBoyEquipUpdate)
     || !VrGameMemory::redirectCall(VrGame::EquipPipBoyUpdateCallSite, VrGame::PipBoyEquipUpdate,
          reinterpret_cast<const void*>(&equipPipBoyUpdateHook)))
      Logger::warn("VR: The call equipping over the Pip-Boy's slot was not found, its queue is not guarded");

    std::unique_ptr<VrWeaponDrawn> weaponDrawn(new VrWeaponDrawn());
    g_weaponDrawn = weaponDrawn.get();
    return weaponDrawn;
  }


  void VrWeaponDrawn::update() {
    uint8_t* actor = player();

    uint8_t* process = actor ? field<uint8_t*>(actor, VrGame::ActorProcess) : nullptr;

    if (!process)
      return;

    if (reinterpret_cast<GetWantDrawnFn>(VrGame::GetWantWeaponDrawn)(actor, nullptr)) {
      if (m_playerHolstered)
        Logger::info("VR: The holstered weapon was drawn by the game");

      m_playerHolstered = false;
      return;
    }

    // A weapon worn on the fist, or none, has no holster
    if (m_playerHolstered) {
      int32_t type = -1;
      equippedWeapon(type);

      if (vrHolsterForWeaponType(type) == VrHolsterKind::None) {
        Logger::info("VR: The equipped weapon has no holster, the hands are raised again");
        m_playerHolstered = false;
      }
    }

    if (m_playerHolstered)
      return;

    // The game holsters the weapon on purpose in these cases
    if (field<uint8_t>(actor, VrGame::PlayerDisabledControls) & VrGame::ControlFighting)
      return;

    if (field<uint32_t>(actor, VrGame::ActorLifeState) != 0)
      return;

    // The game holsters the weapon before it starts sitting down, while the
    // sit state is still 0
    if (field<uint8_t*>(process, VrGame::ProcessFurniture))
      return;

    if (virtualFunction<SitStateFn>(actor, VrGame::GetSitStateSlot)(actor, nullptr) != 0)
      return;

    reinterpret_cast<SetWantDrawnFn>(VrGame::SetWantWeaponDrawn)(actor, nullptr, true);

    if (!m_loggedDraw) {
      Logger::info("VR: The player's weapon is drawn again");
      m_loggedDraw = true;
    }
  }


  // 06/11 (user, MODWVR's childhood: no arms unless the Pip-Boy is open): a script's disabled fighting controls keep the
  // weapon away, the arms stayed in the game's holstered pose, out of sight; the hands go to the controllers then too
  bool VrWeaponDrawn::fightingDisabled() const {
    uint8_t* actor = player();
    bool disabled = actor && (field<uint8_t>(actor, VrGame::PlayerDisabledControls) & VrGame::ControlFighting);
    static bool logged = false;

    if (disabled && !logged) {
      Logger::info("VR: Fighting disabled by a script, the hands take the free pose around their controllers");
      logged = true;
    }

    return disabled;
  }


  void VrWeaponDrawn::holster() {
    uint8_t* actor = player();

    if (!actor || m_playerHolstered)
      return;

    reinterpret_cast<SetWantDrawnFn>(VrGame::SetWantWeaponDrawn)(actor, nullptr, false);

    if (reinterpret_cast<GetWantDrawnFn>(VrGame::GetWantWeaponDrawn)(actor, nullptr)) {
      Logger::info("VR: The game refused to holster the weapon");
      return;
    }

    m_playerHolstered = true;
    playSound(false);
    Logger::info("VR: The player holstered the weapon");
  }


  void VrWeaponDrawn::draw() {
    uint8_t* actor = player();

    if (!actor)
      return;

    if (!m_playerHolstered && reinterpret_cast<GetWantDrawnFn>(VrGame::GetWantWeaponDrawn)(actor, nullptr))
      return;

    reinterpret_cast<SetWantDrawnFn>(VrGame::SetWantWeaponDrawn)(actor, nullptr, true);

    if (!reinterpret_cast<GetWantDrawnFn>(VrGame::GetWantWeaponDrawn)(actor, nullptr)) {
      Logger::info("VR: The game refused to draw the weapon");
      return;
    }

    if (m_playerHolstered)
      playSound(true);

    m_playerHolstered = false;
    Logger::info("VR: The player drew the weapon");
  }


  bool VrWeaponDrawn::weaponOut() {
    uint8_t* actor = player();
    return actor && field<uint8_t*>(actor, VrGame::ActorProcess)
      && reinterpret_cast<GetWantDrawnFn>(VrGame::GetWantWeaponDrawn)(actor, nullptr);
  }


  int32_t VrWeaponDrawn::playerAction() {
    constexpr uintptr_t ProcessAnimAction = 0x2EC;
    uint8_t* actor   = player();
    uint8_t* process = actor && VrGameMemory::readable(reinterpret_cast<uintptr_t>(actor) + VrGame::ActorProcess, sizeof(void*))
      ? field<uint8_t*>(actor, VrGame::ActorProcess) : nullptr;

    if (!process || !VrGameMemory::readable(reinterpret_cast<uintptr_t>(process), ProcessAnimAction + sizeof(int16_t))
     || field<uintptr_t>(process, 0) != VrGame::HighProcessVtable)
      return -1;

    return field<int16_t>(process, ProcessAnimAction);
  }


  void VrWeaponDrawn::cancelReloadAction() {
    constexpr uintptr_t ProcessAnimAction = 0x2EC;
    int32_t action = playerAction();

    if (action != 9 && (action < 15 || action > 17))
      return;

    uint8_t* process = field<uint8_t*>(player(), VrGame::ActorProcess);
    int16_t none = -1;
    std::memcpy(process + ProcessAnimAction, &none, sizeof(none));
  }


  void VrWeaponDrawn::putAway() {
    uint8_t* actor = player();

    if (!actor)
      return;

    reinterpret_cast<SetWantDrawnFn>(VrGame::SetWantWeaponDrawn)(actor, nullptr, false);
    m_playerHolstered = !reinterpret_cast<GetWantDrawnFn>(VrGame::GetWantWeaponDrawn)(actor, nullptr);
  }


  const uint8_t* VrWeaponDrawn::equippedWeapon(int32_t& type) {
    type = -1;

    uint8_t* actor   = player();
    uint8_t* process = actor ? field<uint8_t*>(actor, VrGame::ActorProcess) : nullptr;

    if (!process)
      return nullptr;

    uint8_t* entry = virtualFunction<WeaponEntryFn>(process, VrGame::ProcessWeaponInfoSlot)(process, nullptr);
    auto weapon = entry ? field<const uint8_t*>(entry, VrGame::InventoryEntryForm) : nullptr;

    if (weapon)
      type = field<int8_t>(weapon, VrGame::WeaponAnimationType);

    return weapon;
  }


  void VrWeaponDrawn::playSound(bool pickUp) const {
    int32_t type = -1;
    const uint8_t* weapon = equippedWeapon(type);

    if (weapon)
      reinterpret_cast<PickUpSoundFn>(VrGame::PlayPickUpSound)(player(), nullptr, weapon, pickUp, 0);
  }


  uint32_t __fastcall VrWeaponDrawn::equipWaitHook(
          uint8_t*              animData,
          void*                 unused,
          int32_t               section) {
    uint32_t action = reinterpret_cast<GetGroupActionFn>(VrGame::AnimGetGroupAction)(animData, nullptr, section);

    if (!g_weaponDrawn || !animData || section != VrGame::AnimSectionWeapon
     || action >= VrGame::AnimActionStop || field<uint8_t*>(animData, VrGame::AnimDataActor) != player())
      return action;

    uintptr_t slot = section * sizeof(void*);

    if (!field<uint8_t*>(animData, VrGame::AnimDataSectionSequences + slot))
      return action;

    uint8_t group = uint8_t(field<uint16_t>(animData, VrGame::AnimDataSectionGroups + section * sizeof(uint16_t)));

    if (group != VrGame::AnimGroupEquip && group != VrGame::AnimGroupUnequip)
      return action;

    // Sitting and sleeping wait for the actor's holster action to end, which
    // only happens once the holster sequence has really finished
    uint8_t* process = field<uint8_t*>(player(), VrGame::ActorProcess);

    if (group == VrGame::AnimGroupUnequip && process && field<uint8_t*>(process, VrGame::ProcessFurniture)) {
      if (!g_weaponDrawn->m_loggedFurniture) {
        Logger::info("VR: The weapon is holstered with its animation before using furniture");
        g_weaponDrawn->m_loggedFurniture = true;
      }

      return action;
    }

    // 18/11 (user: "the draw animation is bugged in the third person": a fast draw first, then the right one; the first rifle draw late):
    // this hook ends the player's equip / unequip at once (the first person's draw without animation) on BOTH of the player's animation
    // data, the third person's too: the game's third-person draw was cut as it began and the character jumped into the aim pose (then
    // the game played the rest of it again). In the power armour's third person the game's own draw and holster are played whole
    if (vrPowerArmorThirdActive()) {
      static uint8_t lastGroup = 0;
      static uint8_t* lastData = nullptr;
      static uint32_t logs = 0;

      if ((group != lastGroup || animData != lastData) && logs < 40) {
        logs++;
        uint8_t* third = reinterpret_cast<uint8_t* (__thiscall*)(uint8_t*, uint32_t)>(0x00950A60)(player(), 0);
        Logger::info(str::format("VR: PowerArmor: third person: the game's ", group == VrGame::AnimGroupEquip ? "draw (equip)" : "holster (unequip)",
          " animation played whole on the ", animData == third ? "third-person" : "first-person", " animation (action ", action,
          "); the first person's draw without animation is not applied here"));
      }

      lastGroup = group;
      lastData = animData;
      return action;
    }

    if (!g_weaponDrawn->m_loggedEquip) {
      Logger::info("VR: The weapon is drawn and holstered without animation");
      g_weaponDrawn->m_loggedEquip = true;
    }

    return VrGame::AnimActionStop;
  }


  void __fastcall VrWeaponDrawn::holsterInputHook(
          uint8_t*              actor,
          void*                 unused,
          bool                  drawn) {
    if (g_weaponDrawn && !drawn) {
      if (!g_weaponDrawn->m_loggedHolster) {
        Logger::info("VR: Holding the reload control does not holster the weapon");
        g_weaponDrawn->m_loggedHolster = true;
      }

      return;
    }

    reinterpret_cast<SetWantDrawnFn>(VrGame::SetWantWeaponDrawn)(actor, nullptr, drawn);
  }

  namespace {
    std::atomic<bool> g_dropWanted = { false };
    const void*       g_dropForm   = nullptr;
    VrVector3         g_dropAt     = { };
    bool              g_dropHasAt  = false;
    void*             g_dropScript = nullptr;
    bool              g_dropTried  = false;
    std::atomic<bool> g_dropFailed = { false };
  }


  bool vrWeaponDropTakeFailed() {
    return g_dropFailed.exchange(false);
  }


  void vrWeaponDropRequest(const void* form, const VrVector3* at) {
    g_dropForm  = form;
    g_dropHasAt = at != nullptr;

    if (at)
      g_dropAt = *at;

    g_dropWanted = true;
  }


  void vrWeaponDropOnMainLoop() {
    if (!g_dropWanted.load())
      return;

    // 12/11: no RemoveItem under a menu (the drop stays asked and is made once the menus close)
    if (vrInventoryDefer("a melee weapon dropped (RemoveItem)"))
      return;

    g_dropWanted = false;

    // 02/11 (the log: Drop, DropAlt and an unequip by GetEquippedObject did not compile, on the main loop too): as the
    // knife's and the magazine's scripts that do (the form passed in, PlaceAtMe by the player, put where it is asked)
    if (!g_dropTried) {
      g_dropTried = true;
      g_dropScript = vrNvseCompile(
        "ref rBase\nfloat fCount\nfloat fX\nfloat fY\nfloat fZ\nref rDrop\n"
        "Begin Function { rBase, fCount, fX, fY, fZ }\n"
        "if player.GetItemCount rBase < 1\nreturn\nendif\n"
        "set rDrop to player.PlaceAtMe rBase 1\n"
        "player.RemoveItem rBase 1 1\n"
        "if fCount > 0\nrDrop.SetPos X fX\nrDrop.SetPos Y fY\nrDrop.SetPos Z fZ\nendif\n"
        "SetFunctionValue rDrop\nEnd\n");
      Logger::info(g_dropScript ? "VR: Grip hold: the drop script compiled (as the magazine's)" : "VR: Grip hold: the drop script did not compile");
    }

    void* dropped = nullptr;
    bool ok = g_dropScript && g_dropForm && vrNvseFormRefNumbers(g_dropScript, const_cast<void*>(g_dropForm),
      g_dropHasAt ? 1.0f : 0.0f, g_dropAt.x, g_dropAt.y, g_dropAt.z, dropped) && dropped;
    if (!ok && g_dropForm)
      g_dropFailed = true;

    if (ok)
      vrNvcoopIgnorePointer(dropped, true, "a melee weapon let go of");  // 11/11 (passo 3)

    Logger::info(ok ? "VR: Grip hold: the melee weapon dropped in the world, where the hand let it go"
                    : (g_dropForm ? "VR: Grip hold: the melee weapon could not be dropped" : "VR: Grip hold: no weapon to drop"));
  }

}
