#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_game_ammo.h"
#include "vr_math.h"
#include "vr_quick_wheel.h"

namespace dxvk {

  void vrDrivablesWheelPickedWeapon(const std::string& name);   // vr_drivables.cpp (04/12 l: in a ride the mod's G tapped so it draws it)

  namespace {

    // Steepest the wheel tilts to face the eyes, in radians (70 degrees)
    constexpr float MaxPitch = 1.22f;

    const VrQuickWheelPicking Picking;

  }


  VrQuickWheel::VrQuickWheel(VrPainter& painter, IVRBackend& backend, VrGameImages& images)
  : m_panel(painter, backend, VrPanelId::QuickWheel),
    m_list(VrQuickWheelImageLayout::ImageSize, VrQuickWheelImageLayout::ImageSize),
    m_images(images) { }


  namespace { bool g_wheelBothHands = true; }

  void vrWheelBothHandsConfigure(bool on) {
    g_wheelBothHands = on;
    Logger::info(on ? "VR: Wheel: in both hands (the left grip, then the left trigger, the left hand empty; with a weapon in the right the choice goes to the LEFT hand) (d3d9.vrWheelBothHands)"
                    : "VR: Wheel: the right hand only (d3d9.vrWheelBothHands = False)");
  }

  bool vrWheelBothHands() {
    return g_wheelBothHands;
  }


  VrQuickWheelEvent VrQuickWheel::update(const VrQuickWheelInput& input) {
    m_drawsWeapon = false;
    m_offhandPicked = false;

    bool pressed = input.held && !m_held;
    m_held = input.held;

    if (m_failed)
      return VrQuickWheelEvent::None;

    if (!m_open) {
      if (!pressed || !input.head || !input.hand)
        return VrQuickWheelEvent::None;

      if (!VrGameHotKeys::available()) {
        m_failed = true;
        return VrQuickWheelEvent::None;
      }

      open(input);
      return VrQuickWheelEvent::Opened;
    }

    // Tracking lost
    if (!input.head || !input.hand) {
      close();
      return VrQuickWheelEvent::Closed;
    }

    VrVector3 local = vrTransformPoint(vrInverse(m_pose), input.hand->position);
    int32_t picked = vrPickQuickWheelCell({ local.x, local.y }, m_view.picked, Picking);

    VrQuickWheelEvent event = VrQuickWheelEvent::None;

    if (picked != m_view.picked) {
      m_view.picked = picked;
      m_drawn = false;

      if (picked >= 0)
        event = VrQuickWheelEvent::Picked;
    }

    // 19/11: back in the middle after pointing at a cell: the hub is "Guardar"
    if (picked >= 0)
      m_leftHub = true;

    bool hub = m_leftHub && picked < 0;

    if (hub != m_view.hub) {
      m_view.hub = hub;
      m_drawn = false;

      if (hub)
        event = VrQuickWheelEvent::Picked;
    }

    if (!input.held && hub && !m_cancelled) {
      Logger::info(str::format("VR: Wheel: ", m_hand ? "right" : "left", " hand chose GUARDAR (the hub) -> put away what that hand holds"));
      close();
      return VrQuickWheelEvent::PutAway;
    }

    if (!input.held) {
      VrQuickWheelEvent chosen = m_cancelled ? VrQuickWheelEvent::Closed : choose(m_view.picked);
      m_cancelled = false;
      close();
      return chosen;
    }

    show();
    return event;
  }


  void VrQuickWheel::close() {
    m_open = false;
    m_panel.hide();
  }


  void VrQuickWheel::open(const VrQuickWheelInput& input) {
    // 22/11 (the log: each of 49 openings an 8 ms hitch, the hotkeys read through 435 inventory entries): read again only when
    // the inventory's fingerprint changed (it hashes the hotkeyed entries' counts, so the shown counts stay right)
    {
      uint32_t print = 0, entries = 0;
      bool known = VrGameHotKeys::fingerprint(print, entries);

      if (!known || !m_itemsRead || print != m_itemsPrint || entries != m_itemsEntries) {
        VrGameHotKeys::read(m_items);
        m_itemsRead    = known;
        m_itemsPrint   = print;
        m_itemsEntries = entries;
      }
    }
    fillView(input);

    // Where the hand is, facing the head
    const VrVector3& centre = input.hand->position;
    m_pose = vrComputePanelPoseTowards(*input.head, centre, vrLength(centre - input.head->position), MaxPitch);
    m_pose.position = centre;

    m_view.picked = -1;
    m_drawn = false;
    m_open  = true;
    m_cancelled = false;
    m_offhand = input.offhand;
    m_hand    = input.side;
    m_leftHub = false;
    m_view.hub = false;

    show();

    Logger::info(str::format("VR: Wheel: opened by the ", input.side ? "right" : "left", " hand", input.offhand ? " (a weapon chosen goes to the LEFT hand: the right holds one)" : ""));
  }


  void VrQuickWheel::fillView(const VrQuickWheelInput& input) {
    m_view = VrQuickWheelView();
    m_view.colour = VrGameImages::hudColour();
    m_swapsAmmo   = false;

    for (uint32_t cell = 0; cell < VrQuickWheelCellCount; cell++) {
      uint32_t slot = vrQuickWheelSlot(cell);
      VrQuickWheelCellView& view = m_view.cells[cell];

      if (slot == VrGame::HotKeyAmmoSwapSlot) {
        // The ammunition in the weapon, which the cell swaps when the
        // magazine does not
        const uint8_t* current = VrGameAmmo::available() ? VrGameAmmo::current() : nullptr;

        if (current) {
          std::vector<VrAmmoType> types = VrGameAmmo::types();
          uint32_t others = 0;

          for (const VrAmmoType& type : types) {
            if (type.form != current && type.held > 0)
              others += 1;
          }

          const uint8_t* entry[3] = { nullptr, nullptr, current };
          VrHotKeyItem ammo = VrGameHotKeys::describe(reinterpret_cast<uint8_t*>(entry));

          m_swapsAmmo = !input.manualReload && others > 0;

          view.filled = true;
          view.usable = m_swapsAmmo;
          view.name   = ammo.name;
          view.icon   = m_images.picture(ammo.icon);

          for (const VrAmmoType& type : types) {
            if (type.form == current)
              view.count = uint32_t(std::max(type.held, 0));
          }
        } else {
          view.usable = false;
        }

        continue;
      }

      const VrHotKeyItem& item = m_items[slot];
      view.filled = item.present;
      view.worn   = item.present && item.worn;
      view.usable = item.present;
      view.name   = item.name;
      view.count  = item.count;
      view.icon   = item.present ? m_images.picture(item.icon) : nullptr;

      // The slot's key, as the keyboard numbers them
      if (!view.icon)
        view.mark = item.present ? item.name : std::to_string(slot + 1);
    }
  }


  VrQuickWheelEvent VrQuickWheel::choose(int32_t cell) {
    if (cell < 0) {
      Logger::info("VR: The quick wheel closes with nothing chosen");
      return VrQuickWheelEvent::Closed;
    }

    uint32_t slot = vrQuickWheelSlot(uint32_t(cell));

    if (slot == VrGame::HotKeyAmmoSwapSlot) {
      if (!m_swapsAmmo)
        return VrQuickWheelEvent::Failed;

      VrGameAmmo::swapToNext();
      Logger::info("VR: The quick wheel swaps the ammunition");
      return VrQuickWheelEvent::Used;
    }

    const VrHotKeyItem& item = m_items[slot];

    if (!item.present)
      return VrQuickWheelEvent::Failed;

    bool weapon = item.formType == VrGame::FormTypeWeapon;

    // 19/11 (both hands): opened by the left hand with a weapon out in the right: the weapon is kept for the left hand (vr_offhand decides), not equipped
    if (weapon && m_offhand) {
      m_offhandPicked = true;
      m_offhandItem   = item;
      Logger::info(str::format("VR: Wheel: left hand chose '", item.name, "' -> the LEFT hand (the second weapon)"));
      return VrQuickWheelEvent::Used;
    }

    // The weapon in the hand stays equipped: choosing it draws it
    if (weapon && item.worn) {
      m_drawsWeapon = true;
      Logger::info(str::format("VR: '", item.name, "' is chosen on the quick wheel, it is already equipped"));
      vrDrivablesWheelPickedWeapon(item.name);   // 04/12 l
      return VrQuickWheelEvent::Used;
    }

    if (!VrGameHotKeys::use(slot)) {
      Logger::info(str::format("VR: '", item.name, "' cannot be used now"));
      return VrQuickWheelEvent::Failed;
    }

    m_drawsWeapon = weapon;
    Logger::info(str::format("VR: '", item.name, "' is chosen on the quick wheel"));

    if (weapon)
      vrDrivablesWheelPickedWeapon(item.name);   // 04/12 l
    Logger::info(str::format("VR: Wheel: ", m_hand ? "right" : "left", " hand chose '", item.name, "' -> ", weapon ? "the main weapon (the right hand)" : "used"));
    return VrQuickWheelEvent::Used;
  }


  void VrQuickWheel::show() {
    if (!m_drawn) {
      vrPaintQuickWheel(m_list, m_view, m_images.font());

      if (!m_panel.paint(m_list)) {
        Logger::err("VR: Failed to draw the quick wheel, it is not shown");
        m_failed = true;
        close();
        return;
      }

      m_drawn = true;
    }

    m_panel.show(m_pose, VrQuickWheelImageLayout::Width);
  }

}
