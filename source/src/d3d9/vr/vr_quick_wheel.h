#pragma once

#include <array>
#include <cstdint>

#include "vr_game_hotkeys.h"
#include "vr_game_images.h"
#include "vr_paint_panel.h"
#include "vr_quick_wheel_image.h"
#include "vr_quick_wheel_layout.h"

namespace dxvk {

  /**
   * \brief What the hands do with the quick wheel in a frame
   *
   * Poses in tracking space.
   */
  struct VrQuickWheelInput {
    /// The wheel's control is held: 11/11 the right grip held and the right trigger pulled (the right stick down before)
    bool             held = false;
    /// The head and the right controller, or \c nullptr if not tracked
    const VrPose*    head = nullptr;
    const VrPose*    hand = nullptr;
    /// The ammunition is changed on the magazine (VrManualReload): the
    /// ammunition cell only shows it
    bool             manualReload = false;
    /// 19/11 (d3d9.vrWheelBothHands): opened by the LEFT hand with a weapon out in the right: a weapon chosen is not equipped, it is kept for the left hand
    /// (the second weapon, vr_offhand); taken when the wheel opens
    bool             offhand = false;
    /// 19/11: which hand holds the wheel (0 left, 1 right), for the log
    uint32_t         side = 1;
  };

  enum class VrQuickWheelEvent {
    None,
    /// The wheel opened
    Opened,
    /// Another cell is picked
    Picked,
    /// The wheel closed on a cell, which was used
    Used,
    /// The wheel closed on a cell the game refused, or on an empty one
    Failed,
    /// The wheel closed with no cell picked
    Closed,
    /// 19/11: closed on the hub after a cell was pointed at: put away what that hand holds ("Guardar / Sem arma")
    PutAway,
  };

  /**
   * \brief The quick wheel of hotkeys, at the right hand
   *
   * See findings/quick-menu.md §6. Holding the wheel's control shows a
   * ring of eight cells where the right hand is, facing the head: the
   * seven hotkeys and, at the top, the ammunition. Moving the hand
   * towards a cell picks it; letting go of the control uses it (the game's
   * hotkey wheel equips, unequips or uses the item; the ammunition cell
   * swaps to the next type held, unless the ammunition is changed on the
   * magazine). Letting go with no cell picked does nothing. Hotkeys are
   * given in the Pip-Boy's inventory with the game's own gamepad wheel.
   *
   * A weapon is drawn when it is chosen: picking the weapon already
   * equipped draws it if it is holstered instead of unequipping it.
   *
   * Only used on the game's main thread, outside of the game's update.
   */
  /// 19/11: d3d9.vrWheelBothHands
  void vrWheelBothHandsConfigure(bool on);
  bool vrWheelBothHands();

  class VrQuickWheel {

  public:

    VrQuickWheel(VrPainter& painter, IVRBackend& backend, VrGameImages& images);

    VrQuickWheelEvent update(const VrQuickWheelInput& input);

    /**
     * \brief Closes the wheel at once, using nothing
     */
    void close();

    bool isOpen() const {
      return m_open;
    }

    /// 14/11 (MODWVR 1.1.5's holster toggles): the hotkey slot of the cell picked, or -1 (none picked)
    int32_t pickedSlot() const {
      return m_open && m_view.picked >= 0 ? int32_t(vrQuickWheelSlot(uint32_t(m_view.picked))) : -1;
    }

    /// 14/11: the wheel is used for a holster's toggle this time: closing it uses nothing
    void cancelChoice() {
      m_cancelled = true;
    }

    /**
     * \brief What the last closing on a cell asked of the weapon
     */
    bool drawsWeapon() const {
      return m_drawsWeapon;
    }

    /// 19/11: the weapon the last closing chose for the left hand (opened with offhand), or nullptr
    const VrHotKeyItem* offhandPick() const {
      return m_offhandPicked ? &m_offhandItem : nullptr;
    }

  private:

    VrPaintPanel      m_panel;
    VrPaintList       m_list;
    VrGameImages&     m_images;

    bool              m_open        = false;
    bool              m_held        = false;
    bool              m_failed      = false;
    bool              m_drawsWeapon = false;
    bool              m_cancelled   = false;
    // 19/11 (both hands): opened for the left hand's second weapon; what it chose
    bool              m_offhand     = false;
    uint32_t          m_hand        = 1;
    bool              m_offhandPicked = false;
    // 19/11: the hand left the hub once since it opened (back in it, the hub is "Guardar")
    bool              m_leftHub     = false;
    VrHotKeyItem      m_offhandItem;

    // Where the wheel stands, and the hotkeys it shows
    VrPose            m_pose;
    std::array<VrHotKeyItem, VrGame::HotKeySlotCount> m_items;
    // 22/11: the inventory's fingerprint the hotkeys were read at (reading them is ~8 ms with 435 entries)
    bool              m_itemsRead  = false;
    uint32_t          m_itemsPrint = 0, m_itemsEntries = 0;
    VrQuickWheelView  m_view;
    bool              m_drawn = false;

    // The ammunition cell swaps the ammunition
    bool              m_swapsAmmo = false;

    void open(const VrQuickWheelInput& input);

    void fillView(const VrQuickWheelInput& input);

    VrQuickWheelEvent choose(int32_t cell);

    void show();

  };

}
