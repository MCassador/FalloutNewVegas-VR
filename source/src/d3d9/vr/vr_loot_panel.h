#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "vr_game_images.h"
#include "vr_paint_panel.h"

namespace dxvk {

  /**
   * \brief 07/11: what the loot panel reads each frame
   */
  struct VrLootInput {
    /// In the game, no menu, wheel, bullet time, Titan or aircraft in the way
    bool      allowed = false;
    /// The reference the player would activate (TESObjectREFR*), or 0
    uintptr_t target  = 0;
    /// The hand pointing at it
    VrHand    hand    = VrHand::Right;
    /// That hand's take button (A, X on the left) and the take-all one (B)
    bool      take    = false;
    bool      takeAll = false;
    /// The right stick
    float     x       = 0.0f;
    float     y       = 0.0f;
  };

  /**
   * \brief 07/11 (user, a print of MODWVR's: "the loot like this one"): the loot of a container or a body shown on a
   *    panel at it, where the pointing hand's ray passes, facing the eyes, as MODWVR's (fnv-re/modwvr-exato-saque-deitar.md
   *    part A, reimplemented): the right stick scrolls, A takes one (all of caps or what weighs nothing, asks how many
   *    past 5), A held opens the game's own menu, B takes all. Stage 1: no pickpocketing, no owned containers (the
   *    game's menu as before), no container with a script.
   *
   * The items are read and taken through xNVSE (FNVVR_Bridge.dll): GetNumItems, GetInventoryObject, GetItemCount,
   * GetWeight, GetValue, JIP LN's RemoveItemTarget. Only used on the game's main thread.
   */
  class VrLootPanel {

  public:

    VrLootPanel(VrPainter& painter, IVRBackend& backend, VrGameImages& images);

    /**
     * \brief Follows the target and the buttons for a frame
     * \returns Whether the panel is up: it then takes the take buttons and the right stick's height
     */
    bool update(const VrLootInput& input);

    /// The amount picker is open (it takes the right stick across too)
    bool pickerOpen() const {
      return m_picker;
    }

    /**
     * \brief The target's middle in the game's world (its bound's centre), for the panel's place
     */
    bool targetMiddle(VrVector3& at) const;

    /**
     * \brief Shows the panel
     *
     * \param [in] head Head pose in tracking space
     * \param [in] middle The target's middle, in tracking space
     * \param [in] ray The pointing hand's aim, in tracking space, or \c nullptr
     */
    void show(const VrPose& head, const VrVector3& middle, const VrPose* ray);

    void hide();

  private:

    struct Row {
      uint8_t*    form   = nullptr;
      int32_t     count  = 0;
      float       weight = 0.0f;
      float       value  = 0.0f;
      std::string name;
    };

    VrPaintPanel   m_panel;
    VrPaintList    m_list;
    IVRBackend&    m_backend;
    VrGameImages&  m_images;

    // The target and its checks (cached a while)
    uintptr_t      m_target       = 0;
    uintptr_t      m_lastRefused  = 0;
    // 07/11 (user: "it shows all the time; only when I press B to open it"): opened by B, B tapped closes it, held takes all
    bool           m_open         = false;
    uint64_t       m_bStart       = 0;
    bool           m_bUsed        = false;
    uintptr_t      m_checked      = 0;
    bool           m_checkedOk    = false;
    uint64_t       m_checkedUntil = 0;
    std::vector<std::pair<uintptr_t, uint64_t>> m_deaths;
    uint32_t       m_deathNext    = 0;

    // The list
    std::vector<Row> m_rows;
    std::string    m_title;
    float          m_carried      = -1.0f;
    float          m_carryMax     = -1.0f;
    int32_t        m_sel          = -1;
    int32_t        m_top          = 0;
    uint8_t*       m_selForm      = nullptr;
    uint64_t       m_rebuildAt    = 0;
    bool           m_rebuild      = true;

    // The buttons and the stick
    VrHand         m_hand         = VrHand::Right;
    bool           m_prevTake     = false;
    bool           m_prevAll      = false;
    uint64_t       m_pressStart   = 0;
    bool           m_used         = false;
    int32_t        m_lastDir      = 0;
    uint64_t       m_next         = 0;

    // The amount picker
    bool           m_picker       = false;
    uint8_t*       m_pickerForm   = nullptr;
    int32_t        m_amount       = 1;
    int32_t        m_amountMax    = 1;
    int32_t        m_pickerRow    = 0;
    int32_t        m_hDir         = 0;
    int32_t        m_vDir         = 0;
    uint64_t       m_hStart       = 0;
    uint64_t       m_hNext        = 0;

    // The drawing
    bool           m_dirty        = true;
    bool           m_drawn        = false;
    bool           m_failed       = false;
    uint64_t       m_drawnAt      = 0;
    uint32_t       m_logs         = 0;

    uintptr_t lootable(uintptr_t reference, uint64_t now);
    void rebuild(uint64_t now);
    void controls(const VrLootInput& input, uint64_t now);
    bool take(const Row& row, int32_t count);
    void takeAll();
    void open();
    void scrollTo(int32_t sel);
    void paint();
    void haptic(VrHand hand, float amplitude, int64_t ms);

  };

}
