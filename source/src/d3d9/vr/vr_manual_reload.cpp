#include <algorithm>
#include <cfloat>

#include <windows.h>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_power_armor.h"
#include "vr_game_addresses.h"
#include "vr_game_ammo.h"
#include "vr_game_memory.h"
#include "vr_game_sound.h"
#include "vr_manual_reload.h"
#include "vr_scope.h"
#include "vr_melee.h"
#include "vr_nvse.h"
#include "vr_magazine_drop.h"
#include "vr_reload_styles.h"
#include "vr_sound_keys.h"
#include "vr_weapon_drawn.h"
#include "vr_weapon_hand.h"
#include "vr_offhand.h"

namespace dxvk {

  namespace {

    // PlayerCharacter::ReloadWeaponNV, __thiscall with four stack
    // arguments, returns a bool in AL
    using ReloadWeaponFn = uint32_t (__fastcall*)(uint8_t* player, void* unused,
      uint8_t* weapon, uint32_t animation, uint32_t useMod, uint32_t fromInventory);

    // Actor::GetAnimGroup, __thiscall with four stack arguments, returns
    // the 16-bit group in AX
    using GetAnimGroupFn = uint32_t (__fastcall*)(uint8_t* actor, void* unused,
      uint32_t group, void* weaponEntry, uint32_t checkHandToHand, void* animation);

    // Process virtual function, __thiscall without arguments, returns the
    // clip's inventory entry
    using GetCurrentAmmoFn = uint8_t* (__fastcall*)(uint8_t* process, void* unused);

    // Process virtual function, __thiscall without arguments, returns the
    // equipped weapon's inventory entry
    using GetWeaponInfoFn = uint8_t* (__fastcall*)(uint8_t* process, void* unused);

    // InventoryChanges::GetInventoryChanges, __cdecl with the reference
    using GetInventoryChangesFn = uint8_t* (__cdecl*)(uint8_t* reference);

    // InventoryChanges::GetObjectCount, __thiscall with the item
    using InventoryObjectCountFn = int32_t (__fastcall*)(uint8_t* changes, void* unused, const uint8_t* item);

    // ItemChange::HasModEffectActive, __thiscall with the effect, returns a
    // bool in AL
    using HasModEffectFn = uint32_t (__fastcall*)(uint8_t* entry, void* unused, uint32_t effect);

    // Interface::ShowMessage, __cdecl with the text, the face, the image,
    // the sound, the time and whether it is shown at once
    using ShowHudMessageFn = uint32_t (__cdecl*)(const char* text, uint32_t emotion, const char* image,
      const char* sound, float time, uint32_t instant);

    // Frames during which the clip of a reload is watched: the equipment
    // queue fills it a frame or so after the reload
    constexpr uint32_t ClipWatchFrames = 4;

    // Clip count logged when the player has no clip
    constexpr int32_t NoClip = -1;

    // Animation group StartAttack does not take for the jam's, so that it
    // plays no jam animation
    constexpr uint32_t NoAnimGroup = 0xFFFF;

    // Part of its travel the rack part of a jammed weapon rests back by
    constexpr float JamRest = 0.3f;

    // How long the message that no rounds are left is shown, in seconds,
    // as V.A.T.S. shows it; none is queued again meanwhile
    constexpr float NoAmmoMessageTime = 2.0f;

    // The sound the game plays when a lock or a terminal needs more skill
    // than the player has (LockPickMenu::Create, BGSTerminal::Activate)
    constexpr const char* NoAmmoSound = "UIPopUpMessageGeneral";

    VrManualReload* g_manualReload = nullptr;

    // 26/10: the player's reload called through: the game's, or a plugin's that took it over first (it calls the game's)
    uintptr_t g_reloadTarget = VrGame::PlayerReloadWeapon;

    std::string moduleOf(uintptr_t address) {
      HMODULE module = nullptr;

      if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCSTR>(address), &module) || !module)
        return "no module";

      char path[MAX_PATH] = { };
      GetModuleFileNameA(module, path, MAX_PATH);
      const char* name = std::strrchr(path, '\\');
      return name ? name + 1 : path;
    }

    // StartAttack's clip reads were redirected: jams can be held
    bool g_holdsJams = false;

    template<typename T>
    T readField(const uint8_t* base, uintptr_t offset) {
      return *reinterpret_cast<const T*>(base + offset);
    }

    uint8_t* player() {
      return *reinterpret_cast<uint8_t* const*>(VrGame::Player);
    }

    uint8_t* currentAmmo(uint8_t* actor) {
      uint8_t* process = actor ? readField<uint8_t*>(actor, VrGame::ActorProcess) : nullptr;

      if (!process)
        return nullptr;

      auto vtable  = readField<const uint8_t*>(process, 0);
      auto getAmmo = reinterpret_cast<GetCurrentAmmoFn>(readField<uintptr_t>(vtable, VrGame::ProcessCurrentAmmoSlot));
      return getAmmo(process, nullptr);
    }

    uint8_t* weaponEntry(uint8_t* actor) {
      uint8_t* process = actor ? readField<uint8_t*>(actor, VrGame::ActorProcess) : nullptr;

      if (!process)
        return nullptr;

      auto vtable = readField<const uint8_t*>(process, 0);
      auto getWeaponInfo = reinterpret_cast<GetWeaponInfoFn>(readField<uintptr_t>(vtable, VrGame::ProcessWeaponInfoSlot));
      return getWeaponInfo(process, nullptr);
    }

    int32_t clipCount(uint8_t* actor) {
      uint8_t* entry = currentAmmo(actor);
      return entry ? readField<int32_t>(entry, VrGame::InventoryEntryCount) : NoClip;
    }

    /**
     * \brief Whether the inventory holds rounds of the clip's ammunition
     *
     * The rounds in the clip are counted in the inventory too, so a weapon
     * loaded round by round needs more than its clip. Without a clip
     * entry, the game's reload decides.
     *
     * \param [in] beyondClip Count only the rounds that are not in the clip
     */
    /// 30/10: rounds of an ammunition in the inventory (the clip's included), -1 if unknown
    int32_t roundsHeld(uint8_t* actor, const uint8_t* ammo) {
      uint8_t* changes = actor && ammo ? reinterpret_cast<GetInventoryChangesFn>(VrGame::GetInventoryChanges)(actor) : nullptr;
      return changes ? reinterpret_cast<InventoryObjectCountFn>(VrGame::InventoryObjectCount)(changes, nullptr, ammo) : -1;
    }

    /// 30/10: d3d9.vrMagazineRounds
    std::atomic<bool> g_magazineRounds = { true };

    /// 30/10: takes rounds out of the inventory (xNVSE bridge), compiled once
    void* g_removeRoundsScript = nullptr;
    bool  g_removeRoundsCompiled = false;

    bool holdsRounds(uint8_t* actor, bool beyondClip) {
      uint8_t* entry = currentAmmo(actor);
      auto ammo = entry ? readField<const uint8_t*>(entry, VrGame::InventoryEntryForm) : nullptr;

      uint8_t* changes = ammo ? reinterpret_cast<GetInventoryChangesFn>(VrGame::GetInventoryChanges)(actor) : nullptr;

      if (!changes)
        return true;

      int32_t held = reinterpret_cast<InventoryObjectCountFn>(VrGame::InventoryObjectCount)(changes, nullptr, ammo);
      return held > (beyondClip ? readField<int32_t>(entry, VrGame::InventoryEntryCount) : 0);
    }

    /**
     * \brief The ammunition a hand takes behind the back
     *
     * The clip's type while rounds of it are left, otherwise the first
     * type of the weapon's list with rounds left, see findings/quick-menu.md
     * §6, decision 3.
     *
     * \param [in] beyondClip Count only the rounds that are not in the clip
     * \returns The ammunition, or \c nullptr if no type has rounds left
     */
    const uint8_t* ammoToTake(uint8_t* actor, bool beyondClip) {
      uint8_t* entry = currentAmmo(actor);
      auto current = entry ? readField<const uint8_t*>(entry, VrGame::InventoryEntryForm) : nullptr;
      int32_t clip = entry ? readField<int32_t>(entry, VrGame::InventoryEntryCount) : 0;

      if (!VrGameAmmo::available())
        return holdsRounds(actor, beyondClip) ? current : nullptr;

      std::vector<VrAmmoType> types = VrGameAmmo::types();

      for (const VrAmmoType& type : types) {
        if (type.form == current && type.held > (beyondClip ? clip : 0))
          return current;
      }

      for (const VrAmmoType& type : types) {
        if (type.form != current && type.held > 0)
          return type.form;
      }

      // A weapon whose ammunition the list does not give
      return types.empty() && holdsRounds(actor, beyondClip) ? current : nullptr;
    }

    const char* callerName(uintptr_t returnAddress) {
      switch (returnAddress) {
        case VrGame::ReloadReturnControl:   return "reload control";
        case VrGame::ReloadReturnEmptyClip: return "empty clip";
        default:                            return "game";
      }
    }

    // 13/11 (d3d9.vrTitanInstantSwap, see vr_weapon_hand.cpp g_titanInstantSwap): Actor_AddWornItem (0x0088DB20) reloads the
    // weapon it equips at this return; piloting, its reload action is cut each frame until the weapon is out (at most 6 s)
    constexpr uintptr_t ReloadReturnEquip = 0x0088DF73;
    struct TitanSwap {
      bool        on = false;
      bool        foot = false;   // 20/11: on foot (d3d9.vrEquipNoAnim), not piloting
      bool        away = false;
      std::string weapon;
      uint32_t    cuts = 0, frames = 0, logs = 0;
      int32_t     firstAction = -1;
      std::chrono::steady_clock::time_point since = { };
    } g_titanSwap;

    bool playerWeaponOut() {
      using IsWeaponOutFn = uint32_t (__fastcall*)(uint8_t*, void*);
      uint8_t* actor = player();
      uint8_t* process = actor ? readField<uint8_t*>(actor, VrGame::ActorProcess) : nullptr;

      if (!process)
        return false;

      auto vtable = readField<const uint8_t*>(process, 0);
      return (reinterpret_cast<IsWeaponOutFn>(readField<uintptr_t>(vtable, VrGame::ProcessIsWeaponOutSlot))(process, nullptr) & 0xFF) != 0;
    }

    // 20/11 (DIAGNOSTIC ONLY, user: "a weapon picked from the Pip-Boy or the wheel plays the game's animation, the arm moves; from the holster it
    // does not"): for 3 s after an equip (Actor_AddWornItem's reload) or a draw, each change of the player's action, the animation groups of each
    // section (first and third person), the weapon out and FNVVR's placement path
    struct EquipDiag {
      bool        on = false;
      std::string what;
      std::string last;
      uint32_t    lines = 0;
      std::chrono::steady_clock::time_point since = { };
    } g_equipDiag;
    dxvk::mutex g_equipDiagLock;
    uint32_t g_equipDiags = 0;

    std::string animGroups(uintptr_t anim) {
      if (!anim || !VrGameMemory::readable(anim + VrGame::AnimDataSectionGroups, 8 * sizeof(uint16_t))
       || !VrGameMemory::readable(anim + VrGame::AnimDataSectionSequences, 8 * sizeof(uintptr_t)))
        return "-";

      std::string text;

      for (uint32_t i = 0; i < 8; i++) {
        uint16_t group = *reinterpret_cast<const uint16_t*>(anim + VrGame::AnimDataSectionGroups + i * sizeof(uint16_t));
        uintptr_t sequence = *reinterpret_cast<const uintptr_t*>(anim + VrGame::AnimDataSectionSequences + i * sizeof(uintptr_t));
        text += str::format(i ? " " : "", sequence ? "" : "(", std::hex, group, std::dec, sequence ? "" : ")");
      }

      return text;
    }

    bool playerWeaponOut();

    void equipDiagTick() {
      std::lock_guard<dxvk::mutex> lock(g_equipDiagLock);
      EquipDiag& d = g_equipDiag;

      if (!d.on)
        return;

      float time = std::chrono::duration<float>(std::chrono::steady_clock::now() - d.since).count();
      uintptr_t actor = reinterpret_cast<uintptr_t>(player());

      if (time > 3.0f || !actor) {
        d.on = false;
        Logger::info(str::format("VR: Equip diag: end of ", d.what, " (", d.lines, " change(s) in 3 s)"));
        return;
      }

      using GetAnimationFn = uintptr_t (__thiscall*)(uintptr_t actor, uint32_t which);
      uintptr_t first = reinterpret_cast<GetAnimationFn>(0x00950A60)(actor, 1);
      uintptr_t third = reinterpret_cast<GetAnimationFn>(0x00950A60)(actor, 0);
      std::string now = str::format("action ", VrWeaponDrawn::playerAction(), ", weapon out ", playerWeaponOut() ? 1 : 0,
        ", first-person groups [", animGroups(first), "], third-person [", animGroups(third), "] ((x) = no sequence), FNVVR's placement '", vrWeaponHandPlacePath(), "'");

      if (now != d.last && d.lines < 60) {
        d.lines++;
        d.last = now;
        Logger::info(str::format("VR: Equip diag (", d.what, ") +", time, " s: ", now));
      }
    }

    void titanSwapTick() {
      TitanSwap& s = g_titanSwap;

      if (!s.on)
        return;

      float time = std::chrono::duration<float>(std::chrono::steady_clock::now() - s.since).count();
      // the old weapon can still read as out at the equip's own frame: the end is the weapon out after it was seen away
      // (or out for the whole first second: nothing to wait for)
      bool out = playerWeaponOut();
      s.away = s.away || !out;
      out = out && (s.away || time > 1.0f);

      if (out || time > 6.0f || (s.foot ? !vrEquipNoAnim() : !vrTitanInstantSwap())) {
        s.on = false;

        if (s.foot && s.logs < 60 && ++s.logs)
          Logger::info(str::format("VR: Equip without animation: '", s.weapon, "' ", out ? "out in the hand" : time > 6.0f ? "NOT out after 6 s, left to the game" : "left to the game",
            " ", time, " s after it was equipped; the equip's reload action (", s.firstAction, ") cut in ", s.cuts, " of ", s.frames, " frame(s) (d3d9.vrEquipNoAnim)"));
        else if (s.logs < 60 && ++s.logs)
          Logger::info(str::format("VR: Titan swap: '", s.weapon, "' ", out ? "in BT's hand (the game's weapon out)" : time > 6.0f ? "NOT out after 6 s, left to the game" : "left to the game (out of the Titan)",
            " ", time, " s after it was equipped; its reload action (", s.firstAction, ") cut in ", s.cuts, " of ", s.frames, " frame(s) (d3d9.vrTitanInstantSwap)"));
        return;
      }

      s.frames++;
      int32_t action = VrWeaponDrawn::playerAction();

      if (action == 9 || (action >= 15 && action <= 17)) {
        if (!s.cuts)
          s.firstAction = action;

        VrWeaponDrawn::cancelReloadAction();
        s.cuts++;
      }
    }

    /**
     * \brief How fast the player's reload animations play
     */
    float reloadSpeed(uint8_t* actor) {
      auto animation = actor ? readField<const uint8_t*>(actor, VrGame::PlayerFirstPersonAnimData) : nullptr;
      return animation ? readField<float>(animation, VrGame::AnimDataReloadSpeed) : 1.0f;
    }


    bool inVats() {
      return *reinterpret_cast<const uint32_t*>(VrGame::VatsCameraState) != 0;
    }

    const char* weaponName(const uint8_t* weapon) {
      const char* name = weapon ? readField<const char*>(weapon, VrGame::WeaponFullName) : nullptr;
      return name ? name : "";
    }

    // 14/11 (online: "my BT disappeared"; the log: dismissed from the VR menu, then the Titan Drop Marker could not call
    // another: "Reload of 'Titan Drop Marker' from the empty clip refused, the weapon is reloaded with the hands, clip 0",
    // its round given to the inventory but never into the clip): the call items (TitanFallout's Titan Drop Marker, FNVVR's
    // Sinalizador do Vertibird) are reloaded by the game, never refused for the hands (d3d9.vrCallItemsGameReload)
    bool g_callItemsGameReload = true;

    bool callItem(const uint8_t* weapon) {
      const char* name = weapon && VrGameMemory::readable(reinterpret_cast<uintptr_t>(weapon) + VrGame::WeaponFullName, sizeof(uintptr_t))
        ? readField<const char*>(weapon, VrGame::WeaponFullName) : nullptr;

      if (!name || !VrGameMemory::readable(reinterpret_cast<uintptr_t>(name), 8))
        return false;

      size_t length = strnlen(name, 64);
      std::string text(name, length);
      return (text.find("Titan") != std::string::npos && text.find("Marker") != std::string::npos)
          || text.rfind("Sinalizador do Vertibird", 0) == 0;
    }

    /// 13/11: the clip's ammunition when it is one (not a thrown weapon's own form), or null
    const uint8_t* clipAmmo(uint8_t* actor) {
      uint8_t* entry = currentAmmo(actor);
      auto ammo = entry ? readField<const uint8_t*>(entry, VrGame::InventoryEntryForm) : nullptr;
      return ammo && readField<uint8_t>(ammo, VrGame::FormType) == VrGame::FormTypeAmmo ? ammo : nullptr;
    }

    std::string ammoName(const uint8_t* ammo) {
      return ammo && VrGameAmmo::available() ? VrGameAmmo::name(ammo) : std::string(ammo ? "?" : "none");
    }

    std::string skippedNote(int32_t skipped) {
      return skipped > 0 ? str::format(" (", skipped, " reload line(s) left out before this one)") : std::string();
    }

  }


  void vrSetCallItemsGameReload(bool on) {
    g_callItemsGameReload = on;
    Logger::info(on ? "VR: Reload: the call items (Titan Drop Marker, Sinalizador do Vertibird) reloaded by the game, never by the hands (d3d9.vrCallItemsGameReload)"
                    : "VR: Reload: the call items reloaded by the hands as any weapon, as before 14/11 (d3d9.vrCallItemsGameReload=False)");
  }


  VrManualReload::~VrManualReload() {
    // The table entry and the call stay in place and fall through to the
    // game's functions
    g_manualReload = nullptr;
  }


  std::unique_ptr<VrManualReload> VrManualReload::install() {
    if (g_manualReload)
      return nullptr;

    // 26/10: a plugin may have taken it over first (the manual reload stopped working): the VR hook takes its
    // place and calls it, which calls the game's
    uintptr_t previous = 0;

    if (!VrGameMemory::redirectVirtualChained(VrGame::PlayerReloadWeaponSlot, VrGame::PlayerReloadWeapon,
        reinterpret_cast<const void*>(&VrManualReload::reloadHook), &previous))
      return nullptr;

    g_reloadTarget = previous;

    if (previous != VrGame::PlayerReloadWeapon)
      Logger::info(str::format("VR: The player's reload already goes to 0x", std::hex, previous, std::dec, " (",
        moduleOf(previous), "), the VR hook calls it in its place"));

    if (!VrGameMemory::redirectCall(VrGame::JamAnimGroupCallSite, VrGame::ActorGetAnimGroup,
        reinterpret_cast<const void*>(&VrManualReload::jamGroupHook)))
      Logger::warn("VR: The jam animation call was not found, the player's jams are not logged");

    // Both reads of the clip, or the attack would start after the first
    g_holdsJams = VrGameMemory::redirectCall(VrGame::StartAttackClipCallSite, VrGame::InventoryEntryGetCount,
        reinterpret_cast<const void*>(&VrManualReload::clipCountHook))
      && VrGameMemory::redirectCall(VrGame::StartAttackClipEmptyCallSite, VrGame::InventoryEntryGetCount,
        reinterpret_cast<const void*>(&VrManualReload::clipCountHook));

    if (!g_holdsJams)
      Logger::warn("VR: The clip reads of the attack were not found, jams are left to the game");

    std::unique_ptr<VrManualReload> reload(new VrManualReload());
    reload->m_showsNoAmmo = VrGameMemory::matches(VrGame::NoAmmoMessageReadSite,
        VrGame::NoAmmoMessageRead, sizeof(VrGame::NoAmmoMessageRead))
      && VrGameMemory::matches(VrGame::ShowHudMessage,
        VrGame::ShowHudMessagePrologue, sizeof(VrGame::ShowHudMessagePrologue));

    if (!reload->m_showsNoAmmo)
      Logger::warn("VR: The game's no ammo message was not found, running out of rounds is only felt");

    g_manualReload = reload.get();
    return reload;
  }


  void vrEquipDiagStart(const char* what) {
    std::lock_guard<dxvk::mutex> lock(g_equipDiagLock);

    if (g_equipDiags >= 40)
      return;

    g_equipDiags++;
    g_equipDiag.on    = true;
    g_equipDiag.what  = what ? what : "";
    g_equipDiag.last  = "";
    g_equipDiag.lines = 0;
    g_equipDiag.since = std::chrono::steady_clock::now();
    Logger::info(str::format("VR: Equip diag: start: ", g_equipDiag.what, " (diagnostic only: 3 s of the player's animations follow)"));
  }


  void VrManualReload::update() {
    // 20/11 (d3d9.vrEquipNoAnim): MODWVR's equip speed 20, every frame
    vrEquipNoAnimTick(reinterpret_cast<uintptr_t>(player()));

    // 13/11 (d3d9.vrTitanInstantSwap): a weapon equipped while piloting, its reload action cut until it is out
    titanSwapTick();
    // 20/11: diagnostic only
    equipDiagTick();

    int32_t clip = clipCount(player());

    std::lock_guard<dxvk::mutex> lock(m_mutex);

    if (!m_watchFrames)
      return;

    m_watchFrames -= 1;

    if (clip != m_watchedClip) {
      Logger::info(str::format("VR: Clip after the reload: ", clip, ", ",
        ClipWatchFrames - 1 - m_watchFrames, " frame(s) later"));
      m_watchedClip = clip;
    }
  }


  namespace {
    // 22/11 (d3d9.vrEjectMagazineButton)
    bool     g_ejectButton     = true;
    uint32_t g_ejectButtonLogs = 0;

    void ejectLog(const std::string& line) {
      if (g_ejectButtonLogs++ < 80)
        Logger::info(line);
    }

    // What the game would activate now (Interface::GetActivateREFR, as VrActivateTarget reads it); ~0 when that cannot be read
    uintptr_t activateTarget() {
      static const bool known = VrGameMemory::matches(VrGame::GetActivateRef, VrGame::GetActivateRefPrologue, sizeof(VrGame::GetActivateRefPrologue));
      return known ? reinterpret_cast<uintptr_t (__cdecl*)()>(VrGame::GetActivateRef)() : ~uintptr_t(0);
    }
  }


  void vrEjectMagazineButtonConfigure(bool on) {
    g_ejectButton = on;
    Logger::info(on ? "VR: Eject button: A ejects the magazine of the gun in the RIGHT hand, X the one in the LEFT (the main gun there or the wheel's second gun), when the "
                      "press would activate nothing: it falls from the well as one let go of (d3d9.vrEjectMagazineButton)"
                    : "VR: Eject button: off: A and X as before (d3d9.vrEjectMagazineButton = False)");
  }


  bool vrReloadTakesEjectButton(uint32_t hand, bool pressed, bool allowed) {
    static bool was[2]     = { };
    static bool latched[2] = { };

    if (hand > 1)
      return false;

    bool rise  = pressed && !was[hand];
    was[hand]  = pressed;

    if (!pressed) {
      latched[hand] = false;
      return false;
    }

    // Held: the press stays what it was on its first frame
    if (!rise)
      return latched[hand];

    latched[hand] = false;

    if (!g_ejectButton || !allowed)
      return false;

    const char* button = hand ? "A" : "X";
    bool second  = hand == 0 && vrOffhandHolds(0) && !vrOffhandMeleeActive();
    bool swapped = g_manualReload && g_manualReload->swappedForButton();

    // The button of the hand that holds no gun is the game's as before (X with the gun in the right hand: its reload / ammunition; A with it in the left)
    if (!second && (!g_manualReload || (hand == 0) != swapped))
      return false;

    uintptr_t target = activateTarget();

    if (target) {
      ejectLog(str::format("VR: Eject button: ", button, " pressed: ", target == ~uintptr_t(0) ? "what the game activates cannot be read (another executable): not ejected"
        : str::format("the game activates the reference 0x", std::hex, target, std::dec, " with it: not ejected")));
      return false;
    }

    std::string why;

    if (second) {
      latched[hand] = vrOffhandEjectRequest(why);
      ejectLog(latched[hand] ? std::string("VR: Eject button: X pressed with nothing to activate: the second gun's magazine is ejected (vr_offhand)")
        : str::format("VR: Eject button: X pressed: the second gun's magazine not ejected: ", why));
      return latched[hand];
    }

    latched[hand] = g_manualReload->askEjectByButton(hand == 0, why);
    ejectLog(latched[hand] ? str::format("VR: Eject button: ", button, " pressed with nothing to activate: the magazine of the gun in the ", hand ? "RIGHT" : "LEFT", " hand is ejected")
      : str::format("VR: Eject button: ", button, " pressed: not ejected: ", why, " (the press goes to the game)"));
    return latched[hand];
  }


  bool VrManualReload::askEjectByButton(bool leftGun, std::string& why) {
    if (m_kind != VrReloadKind::Magazine)
      why = "the weapon's hand reload is not a detachable magazine (rounds, a break action, a cylinder, or none)";
    else if (leftGun != m_btnSwapped)
      why = m_btnSwapped ? "the gun is in the LEFT hand (X ejects it)" : "the gun is in the RIGHT hand (A ejects it)";
    else if (!VrWeaponDrawn::weaponOut())
      why = "the weapon is not out";
    else if (m_btnFired)
      why = "a launcher's round is not a magazine";
    else if (m_btnLocked)
      why = "the lock over the magazine is shut";
    else if (!m_btnWell)
      why = "its magazine's well is not known (the hands or the gun not tracked)";
    else if (m_magazine.state() != VrMagazineState::InWeapon)
      why = "its magazine is not in the weapon";
    else if (m_rack.held())
      why = "the rack part is held";
    else {
      m_ejectAsked = true;
      return true;
    }

    return false;
  }


  void vrSetMagazineRounds(bool enabled) {
    g_magazineRounds = enabled;
    Logger::info(enabled
      ? "VR: Magazines keep their rounds: one stays chambered, a magazine put away behind the back keeps its rounds, one let go of anywhere else is lost"
      : "VR: Magazines are refilled by the game, as before");
  }


  // 22/11 (d3d9.vrPumpSupportHand): see vr_manual_reload.h; the thresholds in VrManualReload::updateHands (PumpDead, PumpBackShare, PumpFrontShare)
  bool g_pumpSupportHand = true;

  void vrPumpSupportHandConfigure(bool on) {
    g_pumpSupportHand = on;
    Logger::info(str::format("VR: Pump (support hand): ", on ? "ON" : "off", " (d3d9.vrPumpSupportHand): a pump gun held with both hands, its action to be worked, "
      "the left hand on it pulls the pump back (past a 1.5 cm dead zone; back at 60 % of its travel) and pushes it forward again (under 25 %) to chamber "
      "the next round; the grab of the pump with the left trigger still works"));
  }

  bool vrPumpSupportHand() {
    return g_pumpSupportHand;
  }


  void VrManualReload::setEnabled(bool enabled) {
    if (enabled != m_enabled) {
      Logger::info(enabled
        ? "VR: Weapons with a detachable magazine, those loaded round by round, break actions, revolvers and launchers are reloaded with the hands"
        : "VR: The weapons are reloaded as in the game");
    }

    m_enabled = enabled;
  }


  VrReloadEvents VrManualReload::updateHands(const VrManualReloadInput& input) {
    uint8_t* character = player();
    uint8_t* entry     = weaponEntry(character);
    uint8_t* weapon    = entry ? readField<uint8_t*>(entry, VrGame::InventoryEntryForm) : nullptr;
    int32_t  clip      = clipCount(character);

    if (weapon != m_lastWeapon) {
      m_magazine.reset();
      m_rounds.reset();
      m_rack.reset();
      m_action.reset();
      m_flick.reset();
      m_lock.reset();
      m_pendingFill = false;
      m_fillFrames  = 0;
      m_magRounds.reset();
      m_magAmmo      = nullptr;
      m_targetFrames = 0;
      m_jammed      = false;
      m_unchambered = false;
      m_refusedClip = -1;
      m_heldAmmo    = nullptr;
      m_lastWeapon  = weapon;
      m_lastClip    = clip;
      m_audit.active = false;
      m_noRackFrames = 0;
      m_pumpOn    = m_pumpWas = m_pumpBack = false;
      m_pumpPull  = m_pumpShown = 0.0f;
    }

    // A weapon is reloaded by hand once its magazine, or the round its
    // reload carries in, was found in the hand, and until another weapon
    // is equipped, even in V.A.T.S. or while it is not drawn in the hand
    if (weapon && input.well)
      m_wellWeapon = weapon;

    bool handled = m_enabled && weapon && weapon == m_wellWeapon;
    bool looping = handled && readField<uint8_t>(weapon, VrGame::WeaponLoopingReload);
    bool hinged  = handled && !looping && input.barrel;
    bool swung   = handled && input.roll;
    bool opening = hinged || swung;

    m_handWeapon = handled ? weapon : nullptr;

    // A jam is cleared by racking, or by taking the magazine out: a weapon
    // loaded round by round with nothing to rack keeps the game's jam
    m_holdsJam = handled && (input.rack || !looping) && !input.fired;

    // How fast the right hand turns comes from its last frame
    VrGameCameraPose lastRight = m_lastRight;
    bool hasLastRight = m_hasLastRight;
    m_hasLastRight = input.rightHand != nullptr;

    if (input.rightHand)
      m_lastRight = *input.rightHand;

    m_loadsRounds = looping;
    m_hasRackPart = handled && input.rack;
    m_hasLockPart = handled && input.lock;
    m_kind        = !handled ? VrReloadKind::None
      : looping ? VrReloadKind::Rounds
      : hinged  ? VrReloadKind::BreakAction
      : swung   ? VrReloadKind::Cylinder
      : VrReloadKind::Magazine;

    // 20/11 (user: with the gun in the LEFT hand the RIGHT hand neither takes the magazine out nor puts one in; DIAGNOSTIC ONLY, nothing changed):
    // each press of the magazine hand's trigger (or grip) with the roles swapped, what the reload saw
    static bool s_swapTriggerWas = false, s_swapGripWas = false;
    static uint32_t s_swapDiagLogs = 0;
    bool swapPress = input.swapDiag && ((input.grip && !s_swapTriggerWas) || (input.holdGrip && !s_swapGripWas)) && s_swapDiagLogs < 120;
    const char* swapWhat = input.grip && !s_swapTriggerWas ? "the RIGHT trigger" : "the RIGHT grip";
    s_swapTriggerWas = input.swapDiag && input.grip;
    s_swapGripWas    = input.swapDiag && input.holdGrip;

    if (swapPress && !handled) {
      s_swapDiagLogs++;
      Logger::info(str::format("VR: Left-gun reload diag: ", swapWhat, " pressed: the hands' reload does NOT handle this weapon ('", weaponName(weapon),
        "'): reload by hand on ", m_enabled ? 1 : 0, ", its magazine measured (well) ", input.well ? 1 : 0, ", the weapon whose well was measured ",
        weapon && weapon == m_wellWeapon ? "this one" : "another / none"));
      swapPress = false;
    }

    if (!handled) {
      m_magazine.reset();
      m_rounds.reset();
      m_rack.reset();
      m_action.reset();
      m_flick.reset();
      m_lock.reset();
      m_actionOpen  = false;
      m_pendingFill = false;
      m_lockedBack  = false;
      m_jammed      = false;
      m_unchambered = false;
      m_jamStarted  = false;
      m_rackRest    = 0.0f;
      m_lastClip    = clip;
      m_noRackFrames = 0;
      m_pumpOn    = m_pumpWas = m_pumpBack = false;
      m_pumpPull  = m_pumpShown = 0.0f;
      tickAudit(character, true);
      return VrReloadEvents();
    }

    const VrReloadStyles& styles = vrReloadStyles();

    // 13/11: a shot since the last frame (the clip went down while this layer wrote nothing to it)
    int32_t shotFrom = m_lastClip;
    bool    shot     = clip >= 0 && m_lastClip > 0 && clip < m_lastClip;

    // 13/11: the reload of a frame or two ago, once the game filled the clip; then the clip held to the inventory
    tickAudit(character, false);

    if (styles.ammoGuard) {
      guardClip(character, weapon);
      clip = clipCount(character);
    }

    // The game filled the clip itself: equipping, V.A.T.S., an ammunition
    // swap, a pickup... The magazine is back in the weapon, loaded. The
    // clip of a weapon loaded round by round grows with each round, and a
    // round in the hand stays there.
    if (!looping && clip > m_lastClip && (m_magazine.state() != VrMagazineState::InWeapon || m_pendingFill)) {
      const uint8_t* ammo = clipAmmo(character);
      Logger::info(str::format("VR: The game filled the clip of '", weaponName(weapon),
        "', its magazine is back in the weapon (clip ", m_lastClip, " -> ", clip, ", ", roundsHeld(character, ammo), " '",
        ammoName(ammo), "' in the inventory)"));
      m_lastPath = "the game's own reload";
      m_magazine.reset();
      m_action.reset();
      m_flick.reset();
      m_lock.reset();
      m_pendingFill = false;
      clearJam(weapon, "the game reloaded it");
    }

    // A launcher's round left with the shot: its tube is empty
    if (input.fired && clip == 0 && m_magazine.state() == VrMagazineState::InWeapon) {
      m_magazine.empty();
      Logger::info(str::format("VR: The tube of '", weaponName(weapon), "' is empty"));
    }

    VrMagazineInput magazine;
    magazine.active = input.head && input.rightHand && input.leftHand && input.well && !input.leftOnWeapon;
    // 06/12 (VSS insert diag, vr_magazine.cpp railEnd): why the magazine hand is not free this frame
    magazine.inactiveWhy = !input.head ? "taken from the hand: the head not tracked this frame"
      : !input.rightHand ? "taken from the hand: the gun hand not tracked this frame"
      : !input.leftHand ? "taken from the hand: the magazine hand not tracked this frame"
      : !input.well ? "taken from the hand: the gun's magazine well not measured this frame (its model not drawn / its magazine part not found)"
      : input.leftOnWeapon ? "taken from the hand: the magazine hand's GRIP squeezed, counted as holding the gun (support)" : nullptr;
    // 30/10: a magazine picked up from the ground is held by the grip too
    if (m_floorMagazine && m_magazine.state() != VrMagazineState::InHand && m_magazine.state() != VrMagazineState::Seating)
      m_floorMagazine = false;

    if (!m_floorMagazine && input.floorMagazine && m_kind == VrReloadKind::Magazine && !input.fired
     && m_magazine.state() == VrMagazineState::Out) {
      const uint8_t* ammo = nullptr;
      int32_t rounds = 0;

      if (vrMagazineDropTake(input.floorMagazine, ammo, rounds) && m_magazine.takeIntoHand()) {
        m_floorMagazine = true;
        m_magRounds.pickUp(rounds);
        m_magAmmo  = ammo;
        m_heldAmmo = ammo;
      }
    }

    magazine.grip   = input.grip || (m_floorMagazine && input.holdGrip);
    magazine.hasPouch = input.hasPouch;
    magazine.pouch    = input.pouch;
    // 11/11: the magazine editor's holster, for magazines only (not shells, rounds nor a launcher's missile)
    magazine.hasHolster = input.hasHolster && m_kind == VrReloadKind::Magazine && !input.fired;
    magazine.holster    = input.holster;
    magazine.forceTake  = magazine.hasHolster && input.forceTake;
    magazine.closed = opening && !actionOpen();

    // The rack part is taken by a hand that holds no magazine nor rounds
    bool handEmpty = looping ? m_rounds.state() == VrRoundState::Empty
      : (m_magazine.state() == VrMagazineState::InWeapon || m_magazine.state() == VrMagazineState::Out);

    VrRackInput rack;
    rack.active = magazine.active && input.rack && handEmpty;
    rack.grip       = input.grip;
    rack.rest       = m_rackRest;

    if (magazine.active) {
      const VrGameCameraPose& right = *input.rightHand;

      magazine.hand       = input.leftHand->position;
      magazine.held       = vrPointFromHand(*input.leftHand, input.held);
      magazine.well       = vrPointFromHand(right, *input.well);
      magazine.wellRadius = input.wellRadius;
      magazine.axis       = right.forward * input.axis.x + right.up * input.axis.y + right.right * input.axis.z;
      magazine.head       = *input.head;
      magazine.roundsHeld = m_magazine.state() != VrMagazineState::Out || ammoToTake(character, false);
    }

    // 07/11 (MODWVR §7): the spare on the chest while rounds are left beyond those in the weapon and in the hand
    // 22/11 (d3d9.vrPouchSpareRounds): also a revolver's speed loader, the round of a gun loaded round by round, a break action's shell
    m_spareShown = (m_kind == VrReloadKind::Magazine || (vrPouchSpareRounds() && m_kind != VrReloadKind::None))
      && input.well && ammoToTake(character, true) != nullptr;

    if (rack.active) {
      const VrGameCameraPose& right = *input.rightHand;

      rack.hand   = input.leftHand->position;
      rack.rack   = vrPointFromHand(right, *input.rack);
      rack.axis   = right.forward * input.rackAxis.x + right.up * input.rackAxis.y + right.right * input.rackAxis.z;
      rack.travel = input.rackTravel;
      rack.behind = input.rackBehind;
      rack.radius = input.rackRadius;
      rack.lever  = input.rackLever;
    }

    rack.leverGrip = input.holdGrip;
    rack.dt        = input.frameTime;

    // The lock over the magazine is turned by a hand that holds nothing,
    // with a magazine in the weapon: without one it stays open
    VrLockInput lock;
    lock.active = magazine.active && input.lock && !looping;
    lock.grip   = input.grip;

    if (lock.active) {
      const VrGameCameraPose& right = *input.rightHand;

      lock.hand  = input.leftHand->position;
      lock.pivot = vrPointFromHand(right, *input.lock);
      lock.axis  = right.forward * input.lockAxis.x + right.up * input.lockAxis.y + right.right * input.lockAxis.z;
      lock.arm   = right.forward * input.lockArm.x + right.up * input.lockArm.y + right.right * input.lockArm.z;
      lock.angle = input.lockAngle;
    }

    bool locked = input.lock && !m_lock.open();

    // A press takes the nearest of the magazine, the rack part and the lock
    float toEject = magazine.active && !looping && !locked && m_magazine.state() == VrMagazineState::InWeapon
      ? m_magazine.ejectDistance(magazine) : FLT_MAX;
    float toRack  = rack.active ? m_rack.grabDistance(rack) : FLT_MAX;
    float toLock  = lock.active ? m_lock.grabDistance(lock) : FLT_MAX;

    // Nothing is taken out of a break action or a revolver: opening it
    // empties it. Nothing goes out or in under a shut lock.
    bool rackNearer  = toRack < toEject;
    magazine.blocked = opening || input.fired || rackNearer || locked || toLock < toEject;
    magazine.closed  = magazine.closed || locked;
    rack.blocked     = !(opening || input.fired || rackNearer);
    lock.blocked     = m_magazine.state() != VrMagazineState::InWeapon || toEject <= toLock;

    if (swapPress) {
      s_swapDiagLogs++;
      static const char* const States[] = { "in the weapon", "seating", "in the hand", "out" };
      uint32_t st = uint32_t(m_magazine.state());
      constexpr float Cm = 100.0f / VrGameUnitsPerMetre;
      float toWell = magazine.active ? vrLength(magazine.hand - magazine.well) * Cm : -1.0f;
      VrVector3 mouth = magazine.well + magazine.axis * (0.03f * VrGameUnitsPerMetre);
      float toWay = magazine.active ? vrDistanceToSegment(magazine.held, mouth, magazine.axis, 0.10f * VrGameUnitsPerMetre) * Cm : -1.0f;
      float gunToMag = input.rightHand && input.leftHand ? vrLength(input.leftHand->position - input.rightHand->position) * Cm : -1.0f;
      Logger::info(str::format("VR: Left-gun reload diag: ", swapWhat, " pressed with '", weaponName(weapon), "' in the LEFT hand: the magazine ", st < 4 ? States[st] : "?",
        "; active ", magazine.active ? 1 : 0, " (head ", input.head ? 1 : 0, ", gun frame ", input.rightHand ? 1 : 0, input.swapFrameKnown ? " from the drawn gun" : " = the LEFT CONTROLLER (gun frame not known)",
        ", magazine hand ", input.leftHand ? 1 : 0, ", well ", input.well ? 1 : 0, ", the right hand counted ON the gun (support) ", input.leftOnWeapon ? 1 : 0,
        "); the right controller ", toWell, " cm from the well's centre, ", toWay, " cm from the way in, ", gunToMag, " cm from the gun frame's origin; eject distance ",
        toEject < FLT_MAX ? toEject * 100.0f : -1.0f, " cm (reach 12), rack ", toRack < FLT_MAX ? toRack * 100.0f : -1.0f, " cm, lock ", toLock < FLT_MAX ? toLock * 100.0f : -1.0f,
        " cm; blocked ", magazine.blocked ? 1 : 0, " (opens ", opening ? 1 : 0, ", fired ", input.fired ? 1 : 0, ", rack nearer ", rackNearer ? 1 : 0, ", lock shut ", locked ? 1 : 0,
        "), looping ", looping ? 1 : 0, ", kind ", int(m_kind), ", clip ", clip));
    }

    VrBreakInput action;
    action.active  = magazine.active && hinged;
    action.grip    = input.grip;
    action.blocked = m_magazine.state() == VrMagazineState::InHand || m_magazine.state() == VrMagazineState::Seating;

    if (action.active) {
      const VrGameCameraPose& right = *input.rightHand;

      action.hand   = input.leftHand->position;
      action.breech = magazine.well;
      action.barrel = right.forward * input.barrel->x + right.up * input.barrel->y + right.right * input.barrel->z;
    }

    VrReloadEvents events;
    events.jammed = m_jamStarted.exchange(false);

    // The trigger was pulled and nothing fired: the dry click
    if (events.jammed && input.rightHand) {
      VrAnimationSound click;
      click.sound = readField<const uint8_t*>(weapon, VrGame::WeaponAttackFailSound);
      vrPlayReloadSound(click, rack.active ? rack.rack : input.rightHand->position);
    }

    // A revolver is flicked open about its barrel
    VrFlickInput flick;
    flick.active  = magazine.active && swung;
    flick.blocked = m_magazine.state() == VrMagazineState::Seating || m_rounds.state() == VrRoundState::Loading;
    flick.dt      = input.frameTime;

    if (flick.active && hasLastRight) {
      const VrGameCameraPose& right = *input.rightHand;
      VrVector3 axis = right.forward * input.roll->x + right.up * input.roll->y + right.right * input.roll->z;
      flick.roll = vrTurnRate(lastRight, right, axis, input.frameTime);
    }

    events.rack   = m_rack.update(rack);

    // 22/11 (user: "on the shotguns where I pull the pump, the pull done by the second hand already on the gun: pulling it back unlocks it";
    // d3d9.vrPumpSupportHand): a pump gun (its forend '##Stock', VrWeaponHand::placeRack's pump; logs 18/11: "The weapon's rack part is '##Stock',
    // pulled back 8 cm along the barrel", worked only by the grab: the left trigger with the left hand OFF the gun, magazine.active above needs
    // !leftOnWeapon) held with both hands, while its action must be worked (the spent shell after a shot, the last round fired, a jam): the pump
    // follows the support hand back along the gun, measured as the controllers coming nearer (both hands on the gun aim it along their line, so
    // the gun's frame is not needed); past 60 % of its travel it is back (a click), pushed forward again under 25 % the round is chambered as the
    // grab's Racked does (cycleAction, the haptics, the live round thrown out). Under a 1.5 cm dead zone the hand's place drifts in (1.5 s), so
    // holding the gun never pulls the pump by itself
    m_pumpRackedNow = false;
    {
      constexpr float PumpDead = 0.015f, PumpBackShare = 0.6f, PumpFrontShare = 0.25f, PumpSettle = 1.5f, PumpSpringTime = 0.07f;
      const float travel = std::max(input.rackTravel, 0.01f);
      const float dt     = std::clamp(input.frameTime, 0.0f, 0.1f);
      bool needed = m_unchambered || m_jammed;
      bool can    = vrPumpSupportHand() && looping && input.rack && input.rackPump && !input.rackLever && input.supportOnGun && input.leftOnWeapon
        && input.rightHand && input.leftHand && !m_rack.held() && !inVats();
      bool on     = can && needed;
      float apart = input.rightHand && input.leftHand ? vrLength(input.leftHand->position - input.rightHand->position) / VrGameUnitsPerMetre : 0.0f;

      if (on && !m_pumpWas) {
        m_pumpRef  = apart;
        m_pumpPull = 0.0f;
        m_pumpBack = false;

        if (m_pumpLogs++ < 60)
          Logger::info(str::format("VR: Pump (support hand): '", weaponName(weapon), "' must be worked (", m_jammed ? "jammed" : "nothing fit to fire chambered",
            ", clip ", clip, "): the left hand on the gun pulls its pump back from here (the hands ", apart * 100.0f, " cm apart; dead zone ", PumpDead * 100.0f,
            " cm, back once the pump is ", PumpBackShare * travel * 100.0f, " cm of its ", travel * 100.0f, " cm back, worked once pushed forward under ",
            PumpFrontShare * travel * 100.0f, " cm) (d3d9.vrPumpSupportHand)"));
      }

      if (on) {
        float raw = m_pumpRef - apart;

        // the hand forward of where it was: measured from there; within the dead zone, the pump home: the place drifts to the hand
        if (raw < 0.0f) {
          m_pumpRef = apart;
          raw = 0.0f;
        } else if (raw < PumpDead && !m_pumpBack) {
          m_pumpRef += (apart - m_pumpRef) * std::min(dt / PumpSettle, 1.0f);
          raw = m_pumpRef - apart;
        }

        m_pumpPull  = std::clamp(raw - PumpDead, 0.0f, travel);
        m_pumpShown = m_pumpPull;

        if (!m_pumpBack && m_pumpPull >= PumpBackShare * travel) {
          m_pumpBack = true;
          events.pumpBack = true;

          if (m_pumpLogs++ < 60)
            Logger::info(str::format("VR: Pump (support hand): '", weaponName(weapon), "' pulled back ", m_pumpPull * 100.0f, " cm of its ", travel * 100.0f,
              " cm (the hand ", raw * 100.0f, " cm back): pushed forward again it is worked"));
        } else if (m_pumpBack && m_pumpPull <= PumpFrontShare * travel) {
          m_pumpBack      = false;
          m_pumpRackedNow = true;
          events.rack     = VrRackEvent::Racked;
          // where the sound plays and the round goes from (rack.rack is set only for the grab)
          rack.rack       = vrPointFromHand(*input.rightHand, *input.rack);

          if (m_pumpLogs++ < 60)
            Logger::info(str::format("VR: Pump (support hand): '", weaponName(weapon), "' pushed forward again (", m_pumpPull * 100.0f, " cm back): worked, clip ", clip));
        }
      } else {
        if (m_pumpWas && m_pumpBack && m_pumpLogs++ < 60)
          Logger::info(str::format("VR: Pump (support hand): '", weaponName(weapon), "' let go of while back (", !can ? "the left hand off the gun or the pump not workable"
            : "no longer to be worked", "): it springs home, not worked"));

        m_pumpBack  = false;
        m_pumpPull  = 0.0f;
        m_pumpShown = std::max(0.0f, m_pumpShown - travel / PumpSpringTime * dt);
      }

      m_pumpOn  = on;
      m_pumpWas = on;
    }
    events.action = m_action.update(action);

    VrBreakEvent flicked = m_flick.update(flick);

    if (flicked != VrBreakEvent::None)
      events.action = flicked;

    // What opens: a revolver's cylinder or loading gate, or the action
    const char* opened = swung ? (looping ? "loading gate" : "cylinder") : "action";
    VrVector3 breech = action.active ? action.breech : magazine.well;

    switch (events.action) {
      case VrBreakEvent::Opened:
        if (looping) {
          if (input.animation)
            vrPlayReloadSound(input.animation->hinge.openSound, breech);

          Logger::info(str::format("VR: The loading gate of '", weaponName(weapon), "' is opened, clip ",
            clipCount(character)));
          break;
        }

        openAction(character, weapon, input.animation ? &input.animation->hinge.openSound : nullptr, breech, swung);
        break;

      case VrBreakEvent::Closed:
        if (input.animation)
          vrPlayReloadSound(input.animation->hinge.closeSound, breech);

        Logger::info(str::format("VR: The ", opened, " of '", weaponName(weapon), "' is closed, clip ", clipCount(character)));
        break;

      case VrBreakEvent::None:
        break;
    }

    events.lock = m_lock.update(lock);

    switch (events.lock) {
      case VrLockEvent::Opened:
      case VrLockEvent::Shut: {
        bool open = events.lock == VrLockEvent::Opened;

        if (input.animation)
          vrPlayReloadSound(open ? input.animation->lock.openSound : input.animation->lock.closeSound, lock.pivot);

        Logger::info(str::format("VR: The lock over the magazine of '", weaponName(weapon),
          open ? "' is open" : "' is shut", ", clip ", clipCount(character)));
      } break;

      case VrLockEvent::Grabbed:
      case VrLockEvent::None:
        break;
    }

    m_actionOpen = actionOpen() || (input.lock && m_lock.open());

    // The hand on the lock does nothing with magazines
    if (m_lock.held() || events.lock != VrLockEvent::None) {
      if (magazine.active)
        magazine.inactiveWhy = "taken from the hand: the lock over the magazine held or moved this frame";
      magazine.active = false;
    }

    // The hand on the rack part does nothing with magazines
    if (m_rack.held() || events.rack != VrRackEvent::None) {
      if (magazine.active)
        magazine.inactiveWhy = m_rack.held() ? "taken from the hand: the rack part held" : "taken from the hand: the rack part sprang home / moved this frame";
      magazine.active = false;
    }

    // A weapon loaded round by round takes nothing out: its rounds go in
    // from a handful
    if (looping)
      events.round = updateRounds(input, character, weapon, magazine.active, magazine.closed);
    else
      events.magazine = m_magazine.update(magazine);

    // 22/11 (user: "eject the magazines by pressing A"; d3d9.vrEjectMagazineButton): what the button's checks read (askEjectByButton), then the eject it asked:
    // taken out as the hand's Ejected does (its rounds kept in it, one chambered with a rack part), and let go of at once at the well: the Dropped below
    // (it falls with its rounds, vrMagazineDropFrom puts its start at the well for the renderer's vrMagazineDropAt this frame)
    m_btnSwapped = input.swapDiag;
    m_btnWell    = input.rightHand && input.well;
    m_btnFired   = input.fired;
    m_btnLocked  = locked;

    if (m_ejectAsked) {
      m_ejectAsked = false;
      bool can = !looping && !opening && !input.fired && !locked && !m_rack.held() && events.rack == VrRackEvent::None
        && events.magazine == VrMagazineEvent::None && input.rightHand && input.well;

      if (can && m_magazine.ejectOut()) {
        VrVector3 well = vrPointFromHand(*input.rightHand, *input.well);
        m_heldAmmo = nullptr;

        if (uint8_t* ammoEntry = currentAmmo(character))
          m_magAmmo = readField<const uint8_t*>(ammoEntry, VrGame::InventoryEntryForm);

        int32_t before = clip;
        m_magRounds.eject(clip, input.rack);
        ejectMagazine(character, weapon, input.animation ? &input.animation->out : nullptr, well, input.rack && clip > 0);

        if (!input.rack)
          clearJam(weapon, "its magazine was ejected by the button");

        vrMagazineDropFrom(well, VrVector3 { });
        events.magazine = VrMagazineEvent::Dropped;
        Logger::info(str::format("VR: Eject button: the magazine of '", weaponName(weapon), "' (", input.swapDiag ? "LEFT" : "RIGHT", " hand) ejected with the clip at ", before,
          input.rack && before > 0 ? ", one round stays chambered" : "", ": it falls from the well (", roundsHeld(character, m_magAmmo), " '", ammoName(m_magAmmo),
          "' in the inventory before the fall)"));
      } else {
        Logger::info(str::format("VR: Eject button: the eject of '", weaponName(weapon), "' asked but not done this frame: ", !can ? "the hand's reload took the frame (a part held or an event)"
          : "its magazine was not in the weapon"));
      }
    }

    // What the hand loads the weapon with
    const char* load = hinged ? "shells" : (swung ? "speed loader" : (input.fired ? "round" : "magazine"));

    switch (events.magazine) {
      case VrMagazineEvent::Ejected:
        // The magazine taken out keeps the type it was loaded with
        m_heldAmmo = nullptr;

        // 30/10: and its rounds, but the chambered one
        if (uint8_t* entry = currentAmmo(character))
          m_magAmmo = readField<const uint8_t*>(entry, VrGame::InventoryEntryForm);

        m_magRounds.eject(clip, input.rack);

        ejectMagazine(character, weapon, input.animation ? &input.animation->out : nullptr, magazine.well,
          input.rack && clip > 0);

        // Without a rack part, changing the magazine clears a jam
        if (!input.rack)
          clearJam(weapon, "its magazine was taken out");
        break;

      case VrMagazineEvent::Inserted: {
        loadHeldAmmo();

        // 30/10: a round left in the chamber (a weapon with a rack part)
        // adds to the magazine
        bool chamberedBefore = input.rack && clipCount(character) > 0;
        m_magRounds.insert(chamberedBefore);

        insertMagazine(character, weapon, input.animation ? &input.animation->in : nullptr, magazine.well,
          !input.rack || clipCount(character) > 0);
        m_heldAmmo = nullptr;

        // Filled now (not waiting for the rack): the clip is set once the game filled it
        if (!m_pendingFill && !opening && !input.fired)
          armClipTarget(character);
      } break;

      case VrMagazineEvent::Cleared:
        Logger::info(str::format("VR: The ", load, " of '", weaponName(weapon),
          hinged ? "' are out of the breech" : (swung ? "' is out of the cylinder"
            : (input.fired ? "' is out of the tube" : "' is out of its well"))));
        break;

      case VrMagazineEvent::Engaged:
        Logger::info(str::format(hinged ? "VR: Shells enter the breech of '"
          : (swung ? "VR: A speed loader enters the cylinder of '"
            : (input.fired ? "VR: A round enters the tube of '" : "VR: A magazine enters the well of '")),
          weaponName(weapon), "'"));
        break;

      case VrMagazineEvent::Taken:
        m_heldAmmo = ammoToTake(character, false);
        m_magRounds.take();
        m_magAmmo = m_heldAmmo;
        Logger::info(str::format(hinged ? "VR: New shells for '" : str::format("VR: A new ", load, " for '"),
          weaponName(weapon), hinged ? "' are taken behind the back" : "' is taken behind the back"));
        break;

      case VrMagazineEvent::NoRounds:
        Logger::info(str::format("VR: No rounds left for '", weaponName(weapon), "'",
          hinged ? ", no shells are taken" : str::format(", no ", load, " is taken")));
        break;

      case VrMagazineEvent::Dropped: {
        m_heldAmmo = nullptr;
        Logger::info(str::format("VR: The ", load, " of '", weaponName(weapon), hinged ? "' are let go of" : "' is let go of"));

        // 30/10: a magazine let go of is lost with its rounds (a new one is full)
        int32_t full = weapon ? readField<uint8_t>(weapon, VrGame::WeaponClipRounds) : 0;
        int32_t lost = m_magRounds.drop(full);

        if (g_magazineRounds && !opening && !input.fired && m_magAmmo) {
          // 30/10 (user: "I want to throw it on the ground and pick it up again"): it falls with its rounds, at most
          // the rounds beyond the clip; an empty one needs one round to be made of
          int32_t spare = roundsHeld(character, m_magAmmo) - std::max(clipCount(character), 0);

          // 13/11 (infinite ammo): a magazine never loses rounds that are in the weapon (the inventory below the clip
          // let the game's fills hand out rounds it does not have)
          if (vrMagazineDropAvailable() && (lost > 0 ? spare > 0 : spare >= 1))
            vrMagazineDropRounds(m_magAmmo, std::min(lost, spare));
          else
            loseRounds(m_magAmmo, std::min(lost, std::max(spare, 0)), weapon);
        }
      } break;

      case VrMagazineEvent::Stowed: {
        m_heldAmmo = nullptr;
        int32_t kept = m_magRounds.stow();
        Logger::info(str::format("VR: The ", load, " of '", weaponName(weapon), "' is put back behind the back",
          kept > 0 ? str::format(", its ", kept, " round(s) are kept") : std::string()));
      } break;

      case VrMagazineEvent::None:
        break;
    }

    switch (events.rack) {
      case VrRackEvent::Grabbed:
        Logger::info(str::format("VR: The rack part of '", weaponName(weapon), "' is taken",
          m_lockedBack ? ", locked back" : (m_jammed ? ", jammed" : "")));
        break;

      case VrRackEvent::Released: {
        static uint32_t releaseLogs = 0;

        if (releaseLogs++ < 20)
          Logger::info(str::format("VR: The rack part of '", weaponName(weapon), "' is let go of, it springs home"));
      } break;

      case VrRackEvent::Snapped:
        break;

      case VrRackEvent::Racked: {
        const VrAnimationSound* sound = input.animation && input.animation->hasRack ? &input.animation->rack.sound : nullptr;
        static uint32_t servedLogs = 0;

        if (servedLogs++ < 20)
          Logger::info(str::format("VR: The rack part of '", weaponName(weapon), m_pumpRackedNow
            ? "' worked by the support hand on the gun: back and forward again (d3d9.vrPumpSupportHand)"
            : "' pulled back past 60 % of its travel: served while held"));

        if (looping)
          cycleAction(character, weapon, sound, rack.rack);
        else
          rackWeapon(character, weapon, sound, rack.rack);

        clearJam(weapon, "it was racked");
      } break;

      case VrRackEvent::None:
        break;
    }

    if (m_fillFrames)
      m_fillFrames -= 1;

    if (m_targetFrames)
      applyClipTarget(character, weapon);

    // The shot that empties a lever-action weapon leaves nothing
    // chambered: the next round must be cycled in by hand
    int32_t lastClip = m_lastClip;
    m_lastClip = clipCount(character);

    if (looping && input.rack && lastClip > 0 && m_lastClip == 0 && !m_unchambered.exchange(true)) {
      Logger::info(str::format("VR: '", weaponName(weapon), "' fired its last round, its action must be worked "
        "once rounds are loaded"));
    }

    // 13/11 (MODWVR 1.1.4's manual action, fnv-re/modwvr-exato-ferrolho.md §2.3 and §5.2): a tube gun with a
    // pump or a lever keeps the spent shell in its chamber after every shot: it fires again once the pump or lever is
    // worked. Not in V.A.T.S., whose shots the game's own animations cycle.
    // 23/11 (Another Millenia's MP-153 family, semi-automatic, its operating rod '##PullRod'; d3d9.vrTubeSelfLoading): a tube gun that
    // cycles itself keeps no spent shell in its chamber
    bool selfLoading = looping && input.rack && input.rackSelfLoading && vrTubeSelfLoading();

    if (selfLoading && shot && styles.tubeWorkEachShot) {
      static uint32_t selfLoadingLogs = 0;

      if (selfLoadingLogs++ < 5)
        Logger::info(str::format("VR: '", weaponName(weapon), "' fired (clip ", shotFrom, " -> ", clipCount(character),
          "): a self-loading tube gun (its rack part an operating rod / charging handle), nothing to work (d3d9.vrTubeSelfLoading)"));
    }

    if (looping && input.rack && shot && styles.tubeWorkEachShot && !selfLoading && !inVats() && !m_unchambered.exchange(true)) {
      int32_t skipped = vrReloadLogAllowed();

      if (skipped >= 0)
        Logger::info(str::format("VR: '", weaponName(weapon), "' fired (clip ", shotFrom, " -> ", m_lastClip,
          "): the spent shell stays in the chamber, its ", m_hasRackPart ? "pump or lever" : "action",
          " must be worked to fire again (d3d9.vrTubeWorkEachShot)", skippedNote(skipped)));
    }

    // 13/11: a tube gun waiting for its action to be worked with no rack part to work (not found for 3 s) is let
    // fire again, never stuck
    if (m_unchambered && looping && m_lastClip > 0) {
      // counted only while the weapon is measured in the hand (its port found) and its rack part is not
      m_noRackFrames = input.rack || !input.well ? 0 : m_noRackFrames + 1;

      if (m_noRackFrames > 270) {
        m_unchambered = false;
        m_noRackFrames = 0;
        Logger::warn(str::format("VR: '", weaponName(weapon), "' waited for its action to be worked, but no part of "
          "it to work was found for 3 s: a round is chambered by itself"));
      }
    } else {
      m_noRackFrames = 0;
    }

    // Only a weapon with a magazine is drawn locked back
    m_lockedBack = input.rack && !looping && m_lastClip == 0 && !m_fillFrames;

    if (!input.rack)
      m_rackRest = 0.0f;
    else if (m_lockedBack)
      m_rackRest = input.rackTravel;
    else
      m_rackRest = m_jammed ? JamRest * input.rackTravel : 0.0f;

    m_noAmmoTime = std::max(m_noAmmoTime - input.frameTime, 0.0f);

    if (events.magazine == VrMagazineEvent::NoRounds || events.round == VrRoundEvent::NoRounds)
      showNoAmmo();

    return events;
  }


  bool VrManualReload::holdsAmmo() const {
    VrMagazineState magazine = m_magazine.state();

    // Rounds going into the port are no longer changed
    bool held = m_loadsRounds
      ? m_rounds.state() == VrRoundState::Holding
      : magazine == VrMagazineState::InHand || magazine == VrMagazineState::Seating;

    // A magazine taken out of the weapon is not one taken behind the back
    return held && m_heldAmmo;
  }


  bool VrManualReload::cycleAmmo() {
    if (!holdsAmmo() || !VrGameAmmo::available())
      return false;

    std::vector<VrAmmoType> types = VrGameAmmo::types();
    size_t count = types.size();
    size_t index = 0;

    while (index < count && types[index].form != m_heldAmmo)
      index += 1;

    // The next type with rounds left, after the one held
    for (size_t step = 1; step < count; step++) {
      const VrAmmoType& next = types[(index + step) % count];

      if (next.held > 0 && next.form != m_heldAmmo) {
        m_heldAmmo = next.form;
        Logger::info(str::format("VR: The left hand now holds '", next.name, "'"));
        return true;
      }
    }

    return false;
  }


  void VrManualReload::loadHeldAmmo() {
    if (!m_heldAmmo || !VrGameAmmo::available() || m_heldAmmo == VrGameAmmo::current())
      return;

    VrGameAmmo::select(m_heldAmmo);
  }


  void VrManualReload::showNoAmmo() {
    if (m_noAmmoTime > 0.0f)
      return;

    m_noAmmoTime = NoAmmoMessageTime;

    if (!vrPlayInterfaceSound(NoAmmoSound) && !m_loggedNoAmmoSound) {
      Logger::warn(str::format("VR: The sound '", NoAmmoSound, "' was not found"));
      m_loggedNoAmmoSound = true;
    }

    if (!m_showsNoAmmo)
      return;

    auto setting = reinterpret_cast<const uint8_t*>(VrGame::NoAmmoMessageSetting);
    auto text    = readField<const char*>(setting, VrGame::SettingValue);

    if (!text || !*text)
      return;

    reinterpret_cast<ShowHudMessageFn>(VrGame::ShowHudMessage)(text, VrGame::HudMessageSad,
      nullptr, nullptr, NoAmmoMessageTime, 0);
  }


  VrReloadSituation VrManualReload::situation() const {
    VrReloadSituation situation;
    situation.kind        = m_kind;
    situation.hasRack     = m_hasRackPart;
    situation.magazine    = m_magazine.state();
    situation.rounds      = m_rounds.state();
    situation.clip        = m_lastClip;
    situation.full        = m_refusedClip >= 0 && m_lastClip >= m_refusedClip;
    situation.pendingFill = m_pendingFill;
    situation.jammed      = m_jammed;
    situation.unchambered = m_unchambered;
    situation.actionOpen  = actionOpen();
    situation.hasLock     = m_hasLockPart;
    situation.lockOpen    = m_lock.open();
    return situation;
  }


  void VrManualReload::clearJam(const uint8_t* weapon, const char* how) {
    if (m_jammed.exchange(false))
      Logger::info(str::format("VR: '", weaponName(weapon), "' is no longer jammed: ", how));
  }


  void VrManualReload::ejectMagazine(uint8_t* player, const uint8_t* weapon, const VrAnimationSound* sound,
      const VrVector3& well, bool chamber) {
    // The rounds of the clip are still counted in the inventory: emptying
    // it loses none (findings/reload.md §1). A chambered round stays.
    uint8_t* clip = currentAmmo(player);
    int32_t  rounds = clip ? readField<int32_t>(clip, VrGame::InventoryEntryCount) : NoClip;

    if (clip)
      *reinterpret_cast<int32_t*>(clip + VrGame::InventoryEntryCount) = chamber ? 1 : 0;

    logClipChange(player, weapon, "magazine taken out", rounds, clip ? (chamber ? 1 : 0) : NoClip,
      "its rounds stay in the inventory");
    m_pendingFill = false;

    if (sound)
      vrPlayReloadSound(*sound, well);

    Logger::info(str::format("VR: The magazine of '", weaponName(weapon), "' is taken out with ",
      rounds, " round(s), they stay in the inventory", chamber ? "; one stays chambered" : ""));
  }


  void VrManualReload::openAction(uint8_t* player, const uint8_t* weapon, const VrAnimationSound* sound,
      const VrVector3& breech, bool cylinder) {
    // The shells or cases are thrown out, spent or not: the rounds of the
    // clip are still counted in the inventory, so none is lost
    // (findings/reload.md §1)
    uint8_t* clip = currentAmmo(player);
    int32_t  rounds = clip ? readField<int32_t>(clip, VrGame::InventoryEntryCount) : NoClip;

    if (clip)
      *reinterpret_cast<int32_t*>(clip + VrGame::InventoryEntryCount) = 0;

    logClipChange(player, weapon, cylinder ? "revolver: the cylinder swung out" : "break action: opened", rounds,
      clip ? 0 : NoClip, "its rounds stay in the inventory");

    // A speed loader the hand took while the cylinder was closed stays in
    // the hand
    if (m_magazine.state() != VrMagazineState::InHand)
      m_magazine.empty();

    if (sound)
      vrPlayReloadSound(*sound, breech);

    Logger::info(str::format(cylinder ? "VR: The cylinder of '" : "VR: The action of '", weaponName(weapon),
      cylinder ? "' is swung out, its cases are thrown out, clip " : "' is broken open, its shells are thrown out, clip ",
      rounds, " before: the rounds stay in the inventory"));

    clearJam(weapon, cylinder ? "its cylinder was swung out" : "its action was opened");
  }


  void VrManualReload::insertMagazine(uint8_t* player, uint8_t* weapon, const VrAnimationSound* sound,
      const VrVector3& well, bool chambered) {
    if (!chambered) {
      vrScopeViewPause(2.0f);

      // The clip is filled when the weapon is racked
      m_pendingFill = true;

      if (sound)
        vrPlayReloadSound(*sound, well);

      Logger::info(str::format("VR: A magazine is pushed into '", weaponName(weapon),
        "' with nothing chambered, the weapon must be racked"));
      return;
    }

    const char* path = m_kind == VrReloadKind::BreakAction ? "break action: shells pushed into the breech"
      : m_kind == VrReloadKind::Cylinder ? "revolver: a speed loader pushed into the cylinder"
      : "magazine pushed in (or a launcher's round)";

    if (fillClip(player, weapon, path) && sound)
      vrPlayReloadSound(*sound, well);
  }


  void VrManualReload::rackWeapon(uint8_t* player, uint8_t* weapon, const VrAnimationSound* sound, const VrVector3& rack) {
    if (sound)
      vrPlayReloadSound(*sound, rack);

    int32_t clip = clipCount(player);

    if (m_magazine.state() == VrMagazineState::InWeapon && m_pendingFill) {
      m_pendingFill = false;
      Logger::info(str::format("VR: '", weaponName(weapon), "' is racked, a round is chambered"));

      if (fillClip(player, weapon, "racked: the magazine pushed in fills the clip"))
        m_fillFrames = ClipWatchFrames;

      // 30/10: what the magazine pushed in holds (racked: nothing was chambered)
      armClipTarget(player);
    } else if (m_magazine.state() == VrMagazineState::InWeapon) {
      // 30/10 (user: racking with a round chambered throws it out, as in shooters): the chambered round flies out of
      // the port and the next one is chambered
      uint8_t* entry = currentAmmo(player);

      if (g_magazineRounds && clip > 0 && entry && vrMagazineDropAvailable()) {
        *reinterpret_cast<int32_t*>(entry + VrGame::InventoryEntryCount) = clip - 1;
        m_ejectedRound = readField<const uint8_t*>(entry, VrGame::InventoryEntryForm);
        Logger::info(str::format("VR: '", weaponName(weapon), "' is racked with a round chambered: it is thrown out, clip ",
          clip - 1));
        logClipChange(player, weapon, "racked with a round chambered, it is thrown out", clip, clip - 1,
          "the round leaves the inventory when it lands");
      } else {
        Logger::info(str::format("VR: '", weaponName(weapon), "' is racked, clip ", clip,
          clip > 0 ? ": a round was already chambered, none is lost" : ": the magazine is empty"));
      }
    } else if (clip > 0) {
      // The chambered round comes out (30/10: thrown out of the port)
      if (uint8_t* entry = currentAmmo(player)) {
        *reinterpret_cast<int32_t*>(entry + VrGame::InventoryEntryCount) = 0;

        if (g_magazineRounds && vrMagazineDropAvailable())
          m_ejectedRound = readField<const uint8_t*>(entry, VrGame::InventoryEntryForm);
      }

      Logger::info(str::format("VR: '", weaponName(weapon), "' is racked with no magazine, the chambered round is taken out"));
    } else {
      Logger::info(str::format("VR: '", weaponName(weapon), "' is racked with no magazine and nothing chambered"));
    }
  }


  VrRoundEvent VrManualReload::updateRounds(const VrManualReloadInput& input, uint8_t* player, uint8_t* weapon,
      bool active, bool closed) {
    const VrRoundLoop* loop = input.animation && input.animation->hasLoop ? &input.animation->loop : nullptr;

    VrRoundInput rounds;
    rounds.active = active && loop && input.port;
    rounds.grip   = input.grip;
    rounds.closed = closed;

    if (rounds.active) {
      rounds.hand       = input.leftHand->position;
      rounds.round      = vrPointFromHand(*input.leftHand, input.held);
      rounds.port       = vrPointFromHand(*input.rightHand, *input.port);
      rounds.head       = *input.head;
      rounds.roundsHeld = ammoToTake(player, true) != nullptr;
      rounds.dt         = input.frameTime * reloadSpeed(player);
    }

    VrRoundEvent event = m_rounds.update(rounds, loop ? loop->timing : VrRoundLoopTiming());

    // The loop's sounds, as the game plays them while it loops
    if (loop && m_rounds.state() == VrRoundState::Loading)
      playLoopSounds(*loop, rounds.port);

    switch (event) {
      case VrRoundEvent::Taken:
        m_heldAmmo = ammoToTake(player, true);
        Logger::info(str::format(vrReloadStyles().tubeOneRoundPerGrab && !input.roll ? "VR: A round for '"
          : "VR: A handful of rounds for '", weaponName(weapon), "' is taken behind the back"));
        break;

      case VrRoundEvent::NoRounds:
        Logger::info(str::format("VR: No rounds left for '", weaponName(weapon), "' beyond those loaded, none are taken"));
        break;

      case VrRoundEvent::Started:
        Logger::info(str::format("VR: The rounds reach the loading port of '", weaponName(weapon),
          "', they go in one per loop of the game's loading animation, clip ", clipCount(player)));
        break;

      case VrRoundEvent::Placed:
        if (!loadRound(player, weapon)) {
          m_rounds.refuse();
          event = VrRoundEvent::Full;
        } else if (vrReloadStyles().tubeOneRoundPerGrab && !input.roll) {
          // 13/11 (MODWVR 1.1.4's, fnv-re/modwvr-exato-bolsa.md §9 "tubo?1"): a tube gun takes one round per
          // grab: the hand is empty once it is in, the next one is taken behind the back again (a revolver's gate
          // keeps its handful)
          m_rounds.reset();
          m_heldAmmo = nullptr;

          int32_t skipped = vrReloadLogAllowed();

          if (skipped >= 0)
            Logger::info(str::format("VR: The round is in '", weaponName(weapon), "', the hand is empty: the next one is "
              "taken behind the back (d3d9.vrTubeOneRoundPerGrab)", skippedNote(skipped)));
        }
        break;

      case VrRoundEvent::Stopped:
        Logger::info(str::format("VR: The left hand leaves the loading port of '", weaponName(weapon),
          closed ? "', which closed" : "'", ", it keeps its rounds, clip ", clipCount(player)));
        break;

      case VrRoundEvent::Dropped:
        m_heldAmmo = nullptr;
        Logger::info(str::format("VR: The rounds of '", weaponName(weapon), "' are let go of, clip ", clipCount(player)));
        break;

      case VrRoundEvent::Full:
      case VrRoundEvent::None:
        break;
    }

    return event;
  }


  void VrManualReload::playLoopSounds(const VrRoundLoop& loop, const VrVector3& port) const {
    for (const VrRoundLoopSound& sound : loop.sounds) {
      if (vrSoundKeyCrossed(m_rounds.lastTime(), m_rounds.time(), sound.time))
        vrPlayReloadSound(sound.sound, port);
    }
  }


  bool VrManualReload::loadRound(uint8_t* player, uint8_t* weapon) {
    loadHeldAmmo();

    int32_t before = clipCount(player);

    // 13/11 (user: "some shotguns have infinite ammo"): the game's looping reload (0x0095D450) refuses a round only
    // when the clip EQUALS the capacity or the inventory's count (0x0095D63B..0x0095D675): with the clip ahead of the
    // inventory it adds a round from nothing at every loop. Never asked without a round beyond those loaded.
    if (const uint8_t* ammo = clipAmmo(player)) {
      int32_t held = roundsHeld(player, ammo);

      if (held >= 0 && held <= before) {
        m_refusedClip = before;
        int32_t skipped = vrReloadLogAllowed();

        if (skipped >= 0)
          Logger::info(str::format("VR: Reload of '", weaponName(weapon), "' (tube: one round by the game's looping "
            "reload) refused: no '", ammoName(ammo), "' beyond the ", before, " loaded (", held, " in the inventory)",
            skippedNote(skipped)));
        return false;
      }
    }

    // The game's own looping reload with no animation adds one round
    if (!fillClip(player, weapon, "tube: one round by the game's looping reload")) {
      m_refusedClip = before;
      Logger::info(str::format("VR: '", weaponName(weapon), "' takes no more rounds, clip ", before,
        ": the loading loop stops, the hand keeps its rounds"));
      return false;
    }

    Logger::info(str::format("VR: A round is loaded into '", weaponName(weapon), "', clip ", before, " before",
      m_unchambered ? ", nothing is chambered" : ""));
    return true;
  }


  void VrManualReload::cycleAction(uint8_t* player, uint8_t* weapon, const VrAnimationSound* sound, const VrVector3& rack) {
    if (sound)
      vrPlayReloadSound(*sound, rack);

    int32_t clip = clipCount(player);

    const VrReloadStyles& styles = vrReloadStyles();

    if (clip <= 0) {
      Logger::info(str::format("VR: The action of '", weaponName(weapon), "' is worked with no round loaded"));
    } else if (m_unchambered.exchange(false)) {
      Logger::info(str::format("VR: The action of '", weaponName(weapon), "' is worked, a round is chambered, clip ", clip));
      m_lastPath = "tube: the action worked, a round chambered";
    } else if (styles.tubeWorkEachShot && styles.tubeEjectsLive && g_magazineRounds && vrMagazineDropAvailable()) {
      // 13/11 (MODWVR 1.1.4's, fnv-re/modwvr-exato-ferrolho.md §5.1 "tubo"): worked with a live round
      // chambered, the round flies out of the port (out of the inventory when it lands, picked up it comes back) and
      // the next one from the tube is chambered; with none left nothing is
      if (uint8_t* entry = currentAmmo(player)) {
        *reinterpret_cast<int32_t*>(entry + VrGame::InventoryEntryCount) = clip - 1;
        m_ejectedRound = readField<const uint8_t*>(entry, VrGame::InventoryEntryForm);

        if (clip - 1 <= 0)
          m_unchambered = true;

        logClipChange(player, weapon, "tube: the action worked with a live round chambered, it is thrown out", clip,
          clip - 1, clip - 1 > 0 ? "the next round is chambered (d3d9.vrTubeEjectsLive)"
                                 : "the tube is empty, nothing is chambered (d3d9.vrTubeEjectsLive)");
      }
    } else {
      Logger::info(str::format("VR: The action of '", weaponName(weapon), "' is worked, clip ", clip,
        ": a round was already chambered, none is lost"));
    }
  }


  bool VrManualReload::fillClip(uint8_t* player, uint8_t* weapon, const char* path) {
    // 13/11: the clip and the inventory before, logged once the game filled it (tickAudit)
    beginAudit(player, weapon, path);

    // As the game's callers do, the extended magazine counts if it is installed
    uint8_t* entry = weaponEntry(player);
    uint32_t extended = entry
      ? reinterpret_cast<HasModEffectFn>(VrGame::ItemHasModEffect)(entry, nullptr, VrGame::ModEffectClipSize) & 0xFF
      : 0;

    // No animation: the clip is filled through the equipment queue at the
    // next frame, and the action points are spent as in the game
    uint32_t result = reinterpret_cast<ReloadWeaponFn>(g_reloadTarget)(
      player, nullptr, weapon, 0, extended, 0);

    // 28/10: the equipment change done before a scope draws its own view again
    vrScopeViewPause(2.0f);

    Logger::info(str::format("VR: The clip of '", weaponName(weapon), "' is filled (extended magazine ",
      extended, "): ", (result & 0xFF) ? "reload started" : "refused, the clip is full or no rounds are left"));

    watchClip(clipCount(player));
    return result & 0xFF;
  }


  void VrManualReload::armClipTarget(uint8_t* player) {
    if (!g_magazineRounds)
      return;

    m_targetBefore = clipCount(player);
    m_targetFrames = 2 * ClipWatchFrames;
  }


  void VrManualReload::applyClipTarget(uint8_t* player, const uint8_t* weapon) {
    uint8_t* entry = currentAmmo(player);

    if (!entry) {
      m_targetFrames = 0;
      return;
    }

    int32_t clip = readField<int32_t>(entry, VrGame::InventoryEntryCount);
    m_targetFrames -= 1;

    // Wait for the game's fill, or its last frame
    if (clip == m_targetBefore && m_targetFrames)
      return;

    m_targetFrames = 0;

    int32_t held   = roundsHeld(player, readField<const uint8_t*>(entry, VrGame::InventoryEntryForm));

    int32_t target = m_magRounds.loaded(clip, held < 0 ? clip : held);

    if (target != clip)
      *reinterpret_cast<int32_t*>(entry + VrGame::InventoryEntryCount) = target;

    Logger::info(str::format("VR: Clip of '", weaponName(weapon), "' set to ", target, " (the game filled ", clip,
      m_magRounds.partial() ? str::format(", the magazine pushed in held ", m_magRounds.rounds()) : std::string(", a full magazine"),
      m_magRounds.chambered() ? ", plus the chambered round" : "", ", ", held, " in the inventory)"));
  }


  void VrManualReload::loseRounds(const uint8_t* ammo, int32_t rounds, const uint8_t* weapon) {
    if (!ammo || rounds <= 0)
      return;

    if (!g_removeRoundsCompiled) {
      g_removeRoundsCompiled = true;
      g_removeRoundsScript = vrNvseCompile("ref rAmmo\nfloat fCount\nfloat fB\nfloat fC\nshort iCount\n"
        "Begin Function { rAmmo, fCount, fB, fC }\nset iCount to fCount\nplayer.RemoveItem rAmmo iCount 1\nEnd\n");
    }

    bool removed = g_removeRoundsScript && vrNvseRunRefNumbers(g_removeRoundsScript,
      const_cast<uint8_t*>(ammo), float(rounds), 0.0f, 0.0f);

    Logger::info(str::format("VR: The magazine of '", weaponName(weapon), "' fell with ", rounds, " round(s): ",
      removed ? "they are lost" : "they could not be taken out (no xNVSE bridge), they stay in the inventory"));
  }


  void VrManualReload::guardClip(uint8_t* player, const uint8_t* weapon) {
    // 13/11 (user: "some shotguns have infinite ammo"): the clip is a view on the inventory (findings: ConsumeAmmo
    // 0x008A89A0 takes a shot's rounds from both), so it never holds more than the inventory has. Ahead of it, every
    // shot is free and the game's looping reload (0x0095D450, equality checks only) hands out rounds from nothing.
    // Piloting BT, its guns' ammunition is TitanFallout's and the layer's (keepTitanAmmo): left alone
    if (vrTitanModeActive())
      return;

    uint8_t* entry = currentAmmo(player);
    const uint8_t* ammo = clipAmmo(player);

    if (!entry || !ammo)
      return;

    int32_t clip = readField<int32_t>(entry, VrGame::InventoryEntryCount);

    if (clip <= 0)
      return;

    int32_t held = roundsHeld(player, ammo);

    if (held < 0 || clip <= held)
      return;

    *reinterpret_cast<int32_t*>(entry + VrGame::InventoryEntryCount) = held;
    m_guarded += 1;

    int32_t skipped = vrReloadLogAllowed();

    if (skipped >= 0 || m_guarded <= 5)
      Logger::warn(str::format("VR: Ammo guard: the clip of '", weaponName(weapon), "' held ", clip, " round(s) with only ",
        held, " '", ammoName(ammo), "' in the inventory (last reload path: ", m_lastPath, "): set to ", held, ", ",
        m_guarded, " time(s) this session (d3d9.vrAmmoGuard)", skippedNote(skipped)));
  }


  void VrManualReload::beginAudit(uint8_t* player, const uint8_t* weapon, const char* path) {
    tickAudit(player, true);

    const uint8_t* ammo = clipAmmo(player);
    m_audit.active = true;
    m_audit.path   = path;
    m_audit.weapon = weapon;
    m_audit.ammo   = ammo;
    m_audit.clip   = clipCount(player);
    m_audit.held   = roundsHeld(player, ammo);
    m_audit.frames = ClipWatchFrames;
    m_lastPath     = path;
  }


  void VrManualReload::tickAudit(uint8_t* player, bool flush) {
    if (!m_audit.active)
      return;

    int32_t clip = clipCount(player);

    // The game fills the clip through its equipment queue, a frame or so later
    if (!flush && clip == m_audit.clip && m_audit.frames > 1) {
      m_audit.frames -= 1;
      return;
    }

    m_audit.active = false;

    const uint8_t* ammo = clipAmmo(player);
    int32_t skipped = vrReloadLogAllowed();

    if (skipped < 0)
      return;

    Logger::info(str::format("VR: Reload of '", weaponName(m_audit.weapon), "' (", m_audit.path, "): clip ", m_audit.clip,
      " -> ", clip, ", inventory ", m_audit.held, " '", ammoName(m_audit.ammo), "' -> ", roundsHeld(player, ammo), " '",
      ammoName(ammo), "'", clip > roundsHeld(player, ammo) && ammo ? " (CLIP AHEAD OF THE INVENTORY)" : "",
      skippedNote(skipped)));
  }


  void VrManualReload::logClipChange(uint8_t* player, const uint8_t* weapon, const char* path, int32_t before,
      int32_t after, const char* note) {
    m_lastPath = path;
    int32_t skipped = vrReloadLogAllowed();

    if (skipped < 0)
      return;

    const uint8_t* ammo = clipAmmo(player);
    int32_t held = roundsHeld(player, ammo);
    Logger::info(str::format("VR: Reload of '", weaponName(weapon), "' (", path, "): clip ", before, " -> ", after,
      ", inventory ", held, " -> ", held, " '", ammoName(ammo), "'", note ? str::format(": ", note) : std::string(),
      skippedNote(skipped)));
  }


  void VrManualReload::watchClip(int32_t clip) {
    std::lock_guard<dxvk::mutex> lock(m_mutex);
    m_watchFrames = ClipWatchFrames;
    m_watchedClip = clip;
  }


  uint32_t __fastcall VrManualReload::reloadHook(
          uint8_t*              player,
          void*                 unused,
          uint8_t*              weapon,
          uint32_t              animation,
          uint32_t              useMod,
          uint32_t              fromInventory) {
    uintptr_t caller = VR_RETURN_ADDRESS();
    int32_t   before = clipCount(player);

    // The weapons reloaded by hand are not reloaded by the control or when
    // a shot empties the clip: an empty clip clicks. V.A.T.S. plays its
    // queued shots on its own and waits for the game's reload, so there
    // the game reloads as it does without the hands.
    bool byHand = g_manualReload && weapon && weapon == g_manualReload->m_handWeapon.load()
      && (caller == VrGame::ReloadReturnControl || caller == VrGame::ReloadReturnEmptyClip)
      && !inVats();

    // 18/11 (d3d9.vrPowerArmorThirdGameReload): in the power armour's third person no hands are drawn: the game reloads (empty clip, X)
    if (byHand && vrPowerArmorThirdGameReload()) {
      static uint32_t paSaid = 0;

      if (paSaid++ < 20)
        Logger::info(str::format("VR: PowerArmor: third person: '", weaponName(weapon), "' reloaded by the game (", callerName(caller), "), clip ", before));

      byHand = false;
    }

    // 14/11: a call item's (the Titan Drop Marker, the Vertibird's flare) left to the game, its round into the clip
    if (byHand && g_callItemsGameReload && callItem(weapon)) {
      static uint32_t said = 0;

      if (said++ < 10)
        Logger::info(str::format("VR: Reload of '", weaponName(weapon), "' from the ", callerName(caller),
          ": a call item, reloaded by the game (not refused for the hands), clip ", before, " (d3d9.vrCallItemsGameReload)"));

      byHand = false;
    }

    if (byHand) {
      Logger::info(str::format("VR: Reload of '", weaponName(weapon), "' from the ", callerName(caller),
        " refused, the weapon is reloaded with the hands, clip ", before));

      // 20/11 (diagnostic only)
      if (caller == ReloadReturnEquip && player == ::dxvk::player())
        vrEquipDiagStart(str::format("the equip of '", weaponName(weapon), "' (Actor_AddWornItem's reload refused for the hands)").c_str());

      return 0;
    }

    uint32_t result = reinterpret_cast<ReloadWeaponFn>(g_reloadTarget)(
      player, nullptr, weapon, animation, useMod, fromInventory);

    int32_t after = clipCount(player);

    // The game's own reload (equipping, V.A.T.S...) leaves a round chambered
    if (g_manualReload && (result & 0xFF) && weapon == g_manualReload->m_handWeapon.load())
      g_manualReload->m_unchambered = false;

    Logger::info(str::format("VR: Reload of '", weaponName(weapon), "' from the ", callerName(caller),
      " (return address 0x", std::hex, caller, std::dec, "), animation ", animation,
      ", mod ", useMod & 0xFF, ", from inventory ", fromInventory & 0xFF,
      ": ", (result & 0xFF) ? "started" : "refused", ", clip ", before, " before, ", after, " after"));

    if (g_manualReload)
      g_manualReload->watchClip(after);

    // 20/11 (diagnostic only): an equip (from the Pip-Boy, the wheel, a script): what the animations do next
    if (caller == ReloadReturnEquip && player == ::dxvk::player())
      vrEquipDiagStart(str::format("the equip of '", weaponName(weapon), "' (Actor_AddWornItem's reload ", (result & 0xFF) ? "started" : "refused", ")").c_str());

    // 13/11 (d3d9.vrTitanInstantSwap): piloting, the reload of a weapon being equipped: its action cut until the weapon is out,
    // no XO-16 reload clip for it (the clip is already filled)
    // 20/11 (d3d9.vrEquipNoAnim): on foot too, the same cut (a weapon picked from the Pip-Boy or the wheel: its equip's reload animation not played)
    if (caller == ReloadReturnEquip && player == ::dxvk::player() && !vrTitanInstantSwap() && vrEquipNoAnim()) {
      TitanSwap& s = g_titanSwap;
      s.on     = true;
      s.foot   = true;
      s.away   = false;
      s.weapon = weaponName(weapon);
      s.cuts   = s.frames = 0;
      s.firstAction = -1;
      s.since  = std::chrono::steady_clock::now();

      if (s.logs < 60 && ++s.logs)
        Logger::info(str::format("VR: Equip without animation: '", s.weapon, "' equipped (Pip-Boy, wheel or script): the equip's reload (", (result & 0xFF) ? "started" : "refused",
          ", clip ", after, ") has its action cut until the weapon is out; the equip speed 20 (MODWVR 0x1019E0F0) (d3d9.vrEquipNoAnim)"));

      return result;
    }

    if (caller == ReloadReturnEquip && player == ::dxvk::player() && vrTitanInstantSwap()) {
      TitanSwap& s = g_titanSwap;
      s.on     = true;
      s.foot   = false;
      s.away   = false;
      s.weapon = weaponName(weapon);
      s.cuts   = s.frames = 0;
      s.firstAction = -1;
      s.since  = std::chrono::steady_clock::now();

      if (s.logs < 60 && ++s.logs)
        Logger::info(str::format("VR: Titan swap: '", s.weapon, "' equipped while piloting: the equip's reload (", (result & 0xFF) ? "started" : "refused",
          ", clip ", after, ") cut until it is in BT's hand, no XO-16 reload clip (d3d9.vrTitanInstantSwap)"));

      return result;
    }

    // 27/10: BT's XO-16 plays Titanfall's reload while piloting
    if (result & 0xFF)
      vrTitanNoteReload(before);

    return result;
  }


  int32_t __fastcall VrManualReload::clipCountHook(
          uint8_t*              entry,
          void*                 unused) {
    // A jammed weapon, or an open action, does not fire: the attack
    // sees an empty clip and clicks. The game's own jam goes on in V.A.T.S.
    if (g_manualReload && (g_manualReload->m_jammed.load() || g_manualReload->m_unchambered.load()
        || g_manualReload->m_actionOpen.load())
     && !inVats() && !vrPowerArmorThirdGameReload() && entry == currentAmmo(player()))
      return 0;

    return readField<int32_t>(entry, VrGame::InventoryEntryCount);
  }


  uint32_t __fastcall VrManualReload::jamGroupHook(
          uint8_t*              actor,
          void*                 unused,
          uint32_t              group,
          void*                 entry,
          uint32_t              checkHandToHand,
          void*                 animation) {
    uint32_t found = reinterpret_cast<GetAnimGroupFn>(VrGame::ActorGetAnimGroup)(
      actor, nullptr, group, entry, checkHandToHand, animation);

    if (actor != player())
      return found;

    uint8_t* weapon = weaponEntry(actor);
    weapon = weapon ? readField<uint8_t*>(weapon, VrGame::InventoryEntryForm) : nullptr;

    // A weapon reloaded by hand stays jammed until it is racked: no jam
    // animation, and no attack
    bool byHand = g_manualReload && g_holdsJams && weapon
      && weapon == g_manualReload->m_handWeapon.load() && g_manualReload->m_holdsJam.load() && !inVats();

    Logger::info(str::format("VR: The player's weapon jammed (group 0x", std::hex, group,
      ", animation group 0x", found & 0xFFFF, std::dec, "), clip ", clipCount(actor),
      byHand ? ": it must be racked, the game's jam animation is not played" : ""));

    if (!byHand)
      return found;

    g_manualReload->m_jammed     = true;
    g_manualReload->m_jamStarted = true;
    return NoAnimGroup;
  }


  int32_t vrPlayerClipRounds() {
    // 01/11: the bullet time's marks no more than the rounds in the clip
    uint8_t* pc = player();
    return pc ? clipCount(pc) : -1;
  }

}
