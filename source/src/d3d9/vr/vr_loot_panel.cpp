#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_game_addresses.h"
#include "vr_game_ammo.h"
#include "vr_game_memory.h"
#include "vr_game_nodes.h"
#include "vr_loot_panel.h"
#include "vr_math.h"
#include "vr_nvse.h"

namespace dxvk {

  namespace {

    // MODWVR's image, 420x347 (fnv-re/modwvr-exato-saque-deitar.md A.10), and its width with the user's MODWVR.ini (UI
    // Scale 10 %: 0.283 m; the print the user showed)
    constexpr uint32_t ImageWidth   = 420;
    constexpr uint32_t ImageHeight  = 347;
    constexpr float    PanelWidth   = 0.30f;
    constexpr float    MaxPitch     = 1.05f;

    constexpr int32_t  VisibleRows  = 7;
    constexpr float    RowsTop      = 46.0f;
    constexpr float    RowHeight    = 30.0f;

    // A.8: the stick past this; the list steps after 350 ms then each 110 ms; A held this long opens the game's menu;
    // stacks past this many ask how many (the game's iInventoryAskQuantityAt); the amount steps by 1 then 10 after 1.5 s
    constexpr float    StickPast    = 0.7f;
    constexpr uint64_t FirstStep    = 350;
    constexpr uint64_t NextStep     = 110;
    constexpr uint64_t HoldToOpen   = 500;
    constexpr int32_t  AskPast      = 5;
    constexpr uint64_t AmountTens   = 1500;
    constexpr uint64_t AmountNext   = 60;
    // A.4: a body is looted a second after it died (here: after it is first seen dead)
    constexpr uint64_t FreshBody    = 1000;
    // The list read again this often while it is shown, drawn at most this often
    constexpr uint64_t ReadAgain    = 1000;
    constexpr uint64_t DrawAgain    = 33;

    // 07/11 (the log: the lock, owner and script checks did not compile through NVSE): read from the reference's (and
    // its cell's) extra data, as the game keeps it (BaseExtraList at ref+0x44 / cell+0x28: its first BSExtraData at +4;
    // each one's type at +4 and the next at +8): ExtraScript 0x0D (+0xC the script), ExtraOwnership 0x21 (+0xC the
    // owner), ExtraLock 0x2A (+0xC its data: +8 flags, bit 0 locked)
    constexpr uint8_t  ExtraScript    = 0x0D;
    constexpr uint8_t  ExtraOwnership = 0x21;
    constexpr uint8_t  ExtraLock      = 0x2A;
    constexpr uintptr_t CellExtraData = 0x28;
    constexpr uintptr_t RefParentCell = 0x40;
    constexpr uint32_t  PlayerBaseId  = 0x7;

    uintptr_t extraOfType(uintptr_t list, uint8_t type) {
      if (!list || !VrGameMemory::readable(list + 4, 4))
        return 0;

      uintptr_t data = *reinterpret_cast<const uintptr_t*>(list + 4);

      for (uint32_t i = 0; data && i < 512; i++) {
        if (!VrGameMemory::readable(data, 0x10))
          return 0;

        if (*reinterpret_cast<const uint8_t*>(data + 4) == type)
          return data;

        data = *reinterpret_cast<const uintptr_t*>(data + 8);
      }

      return 0;
    }

    uintptr_t extraField(uintptr_t list, uint8_t type) {
      uintptr_t extra = extraOfType(list, type);
      return extra ? *reinterpret_cast<const uintptr_t*>(extra + 0xC) : 0;
    }

    bool refLocked(uintptr_t reference) {
      uintptr_t lock = extraField(reference + VrGame::RefExtraData, ExtraLock);
      return lock && VrGameMemory::readable(lock + 8, 1) && (*reinterpret_cast<const uint8_t*>(lock + 8) & 1) != 0;
    }

    bool refScripted(uintptr_t reference) {
      return extraField(reference + VrGame::RefExtraData, ExtraScript) != 0;
    }

    // Someone's other than the player's (the reference's owner, else its cell's)
    bool refOwnedByOther(uintptr_t reference) {
      uintptr_t owner = extraField(reference + VrGame::RefExtraData, ExtraOwnership);

      if (!owner && VrGameMemory::readable(reference + RefParentCell, 4)) {
        uintptr_t cell = *reinterpret_cast<const uintptr_t*>(reference + RefParentCell);

        if (cell && VrGameMemory::readable(cell + CellExtraData, 8))
          owner = extraField(cell + CellExtraData, ExtraOwnership);
      }

      if (!owner || !VrGameMemory::readable(owner + 0xC, 4))
        return false;

      return *reinterpret_cast<const uint32_t*>(owner + 0xC) != PlayerBaseId;
    }

    constexpr uint8_t  TypeContainer = 0x1B;
    constexpr uint8_t  TypeNpc       = 0x2A;
    constexpr uint8_t  TypeCreature  = 0x2B;
    constexpr uint32_t CapsFormId    = 0x0000000F;
    constexpr uintptr_t FormId       = 0x0C;

    template<typename T>
    T read(uintptr_t address) {
      return *reinterpret_cast<const T*>(address);
    }

    // The xNVSE scripts, compiled once
    struct Scripts {
      bool  made     = false;
      void* count    = nullptr;   // GetNumItems
      void* object   = nullptr;   // GetInventoryObject i
      void* items    = nullptr;   // GetItemCount of GetInventoryObject i
      void* weight   = nullptr;   // GetWeight
      void* value    = nullptr;   // GetValue
      void* playable = nullptr;   // IsPlayable (armour and weapons)
      void* carried  = nullptr;   // the player's InventoryWeight
      void* carryMax = nullptr;   // the player's CarryWeight
      void* check    = nullptr;   // locked 1, a script on its base 3
      bool  checksScript = false;
      void* owned    = nullptr;   // someone else's (theft, stage 2)
      void* take     = nullptr;   // JIP LN's RemoveItemTarget
      bool  takeKeeps = false;
      void* open     = nullptr;   // Activate player
      void* name     = nullptr;   // the name of a form ($)
    } g;

    bool scripts() {
      if (g.made)
        return g.count && g.object && g.items && g.take && g.open;

      g.made = true;

      if (!vrNvseAvailable()) {
        Logger::info("VR: Loot panel: xNVSE's scripts are not available (FNVVR_Bridge.dll), the game's container menu as before");
        return false;
      }

      g.count  = vrNvseCompile("ref rT\nint n\nBegin Function { rT }\nset n to rT.GetNumItems\nSetFunctionValue n\nEnd\n");
      g.object = vrNvseCompile("ref rT\nfloat fI\nfloat fB\nfloat fC\nfloat fD\nint i\nref rI\n"
        "Begin Function { rT, fI, fB, fC, fD }\nset i to fI\nset rI to rT.GetInventoryObject i\nSetFunctionValue rI\nEnd\n");
      g.items  = vrNvseCompile("ref rT\nfloat fI\nfloat fB\nfloat fC\nfloat fD\nint i\nint n\nref rI\n"
        "Begin Function { rT, fI, fB, fC, fD }\nset i to fI\nset rI to rT.GetInventoryObject i\nif rI\n"
        "set n to rT.GetItemCount rI\nendif\nSetFunctionValue n\nEnd\n");
      g.weight = vrNvseCompile("ref rI\nfloat f\nBegin Function { rI }\nset f to GetWeight rI\nSetFunctionValue f\nEnd\n");
      g.value  = vrNvseCompile("ref rI\nfloat f\nBegin Function { rI }\nset f to GetValue rI\nSetFunctionValue f\nEnd\n");
      g.playable = vrNvseCompile("ref rI\nint p\nBegin Function { rI }\nset p to IsPlayable rI\nSetFunctionValue p\nEnd\n");
      g.carried  = vrNvseCompile("ref rWhom\nfloat f\nBegin Function { rWhom }\nset f to player.GetAV InventoryWeight\n"
        "SetFunctionValue f\nEnd\n");
      g.carryMax = vrNvseCompile("ref rWhom\nfloat f\nBegin Function { rWhom }\nset f to player.GetAV CarryWeight\n"
        "SetFunctionValue f\nEnd\n");

      g.check = vrNvseCompile("ref rT\nref rScrpt\nint iRet\nBegin Function { rT }\nif rT.GetLocked\nset iRet to 1\nelse\n"
        "set rScrpt to rT.GetScript\nif rScrpt\nset iRet to 3\nendif\nendif\nSetFunctionValue iRet\nEnd\n");
      g.checksScript = g.check != nullptr;

      if (!g.check)
        g.check = vrNvseCompile("ref rT\nint iRet\nBegin Function { rT }\nif rT.GetLocked\nset iRet to 1\nendif\nSetFunctionValue iRet\nEnd\n");

      // 22/11 (the log, every session: "a script did not compile: ... if rT.IsOwner player"): IsOwner's one parameter is an
      // optional owner, an NPC base or a faction (type 0x23), and 'player' is the reference: refused, the fallback below
      // took the player's own containers as someone else's. Without it the game asks for the player
      g.owned = vrNvseCompile("ref rT\nref rOwner\nint iRet\nBegin Function { rT }\nset rOwner to rT.GetOwner\nif rOwner == 0\n"
        "set rOwner to rT.GetParentCellOwner\nendif\nif rOwner\nset iRet to 1\nif rT.IsOwner\nset iRet to 0\nendif\nendif\n"
        "SetFunctionValue iRet\nEnd\n");

      // Without IsOwner, any owner is someone else's (no panel there)
      if (!g.owned)
        g.owned = vrNvseCompile("ref rT\nref rOwner\nint iRet\nBegin Function { rT }\nset rOwner to rT.GetOwner\nif rOwner == 0\n"
          "set rOwner to rT.GetParentCellOwner\nendif\nif rOwner\nset iRet to 1\nendif\nSetFunctionValue iRet\nEnd\n");

      // JIP LN's RemoveItemTarget keeps the item's condition and mods; else removed and added again (new condition)
      g.take = vrNvseCompile("ref rT\nref rI\nfloat fN\nint n\nBegin Function { rT, rI, fN }\nset n to fN\n"
        "rT.RemoveItemTarget rI player n\nEnd\n");
      g.takeKeeps = g.take != nullptr;

      if (!g.take)
        g.take = vrNvseCompile("ref rT\nref rI\nfloat fN\nint n\nBegin Function { rT, rI, fN }\nset n to fN\n"
          "rT.RemoveItem rI n\nplayer.AddItem rI n 1\nEnd\n");

      g.open = vrNvseCompile("ref rT\nBegin Function { rT }\nrT.Activate player\nEnd\n");
      g.name = vrNvseCompile("ref rI\nstring_var s\nBegin Function { rI }\nlet s := $rI\nSetFunctionValue s\nEnd\n");

      Logger::info(str::format("VR: Loot panel: the list ", g.count && g.object && g.items ? "read" : "NOT read",
        ", weights ", g.weight ? "yes" : "no", ", values ", g.value ? "yes" : "no", ", playable check ", g.playable ? "yes" : "no",
        ", the player's weight ", g.carried && g.carryMax ? "yes" : "no", ", lock ", g.check ? "yes" : "no",
        g.checksScript ? " (scripted containers left to the game)" : " (scripts NOT checked)",
        ", owner ", g.owned ? "yes" : "no", ", taking ", g.takeKeeps ? "by JIP LN's RemoveItemTarget" : g.take ? "by RemoveItem and AddItem" : "NOT possible",
        ", opening ", g.open ? "yes" : "no"));

      return g.count && g.object && g.items && g.take && g.open;
    }

    std::string lower(const std::string& text) {
      std::string out = text;

      for (char& c : out)
        c = char(std::tolower(uint8_t(c)));

      return out;
    }

    std::string number(float value) {
      char text[32];

      if (std::fabs(value) < 1.0f && value != 0.0f)
        std::snprintf(text, sizeof(text), "%.1f", value);
      else
        std::snprintf(text, sizeof(text), "%.0f", value);

      return text;
    }

    VrColour premultiplied(const VrColour& c, float alpha) {
      return { c.r * alpha, c.g * alpha, c.b * alpha, alpha };
    }

    // A line cut to fit, ending with ".."
    std::string fit(const VrPaintFont& font, const std::string& text, float scale, float width) {
      if (VrPaintList::measureText(font, text, scale) <= width)
        return text;

      std::string cut = text;

      while (!cut.empty() && VrPaintList::measureText(font, cut + "..", scale) > width)
        cut.pop_back();

      return cut + "..";
    }

  }


  VrLootPanel::VrLootPanel(VrPainter& painter, IVRBackend& backend, VrGameImages& images)
  : m_panel(painter, backend, VrPanelId::LootPanel),
    m_list(ImageWidth, ImageHeight),
    m_backend(backend),
    m_images(images) {
    m_deaths.resize(32, { 0, 0 });
  }


  uintptr_t VrLootPanel::lootable(uintptr_t reference, uint64_t now) {
    if (!reference || !VrGameMemory::readable(reference, VrGame::ActorLifeState + 4))
      return 0;

    if (reference == m_checked && now < m_checkedUntil)
      return m_checkedOk ? reference : 0;

    m_checked      = reference;
    m_checkedOk    = false;
    m_checkedUntil = now + 500;

    uintptr_t base = read<uintptr_t>(reference + VrGame::RefBaseForm);

    if (!base || !VrGameMemory::readable(base, 0x10) || !scripts())
      return 0;

    uint8_t type = read<uint8_t>(base + VrGame::FormType);

    // A body: dying or dead (A.3), a second after it was first seen so (A.4)
    if (type == TypeNpc || type == TypeCreature) {
      int32_t life = read<int32_t>(reference + VrGame::ActorLifeState);

      if (life != 1 && life != 2) {
        m_checkedUntil = now + 200;
        return 0;
      }

      auto seen = std::find_if(m_deaths.begin(), m_deaths.end(),
        [reference] (const std::pair<uintptr_t, uint64_t>& d) { return d.first == reference; });

      if (seen == m_deaths.end()) {
        m_deaths[m_deathNext] = { reference, now };
        m_deathNext = (m_deathNext + 1) % uint32_t(m_deaths.size());
        m_checkedUntil = now + 100;
        return 0;
      }

      if (now - seen->second < FreshBody) {
        m_checkedUntil = now + 100;
        return 0;
      }

      m_checkedOk = true;
      return reference;
    }

    if (type != TypeContainer)
      return 0;

    // A container: not locked, no script on it (its OnActivate left to the game), no one else's (stage 2)
    // 07/11: from the game's extra data (the NVSE checks did not compile)
    bool locked = refLocked(reference), scripted = refScripted(reference), owned = refOwnedByOther(reference);

    if (locked || scripted || owned) {
      if (reference != m_lastRefused && m_logs < 30) {
        m_logs++;
        Logger::info(str::format("VR: Loot panel: a container left to the game's menu (", locked ? "locked" : scripted ? "a script on it"
          : "someone else's: theft is stage 2", ")"));
      }

      m_lastRefused = reference;
      return 0;
    }

    m_checkedOk = true;
    return reference;
  }


  void VrLootPanel::rebuild(uint64_t now) {
    m_rebuild   = false;
    m_rebuildAt = now + ReadAgain;
    m_dirty     = true;

    std::vector<Row> rows;
    void* target = reinterpret_cast<void*>(m_target);
    double total = 0.0;

    if (vrNvseNumber(g.count, target, total)) {
      int32_t n = std::clamp(int32_t(total), 0, 300);

      for (int32_t i = 0; i < n; i++) {
        void* form = nullptr;
        double count = 0.0;

        if (!vrNvseFormRefNumbers(g.object, target, float(i), 0.0f, 0.0f, 0.0f, form) || !form
         || !vrNvseNumberRefNumbers(g.items, target, float(i), 0.0f, 0.0f, 0.0f, count) || count < 1.0)
          continue;

        auto bytes = static_cast<uint8_t*>(form);

        if (!VrGameMemory::readable(reinterpret_cast<uintptr_t>(bytes), 0x10))
          continue;

        uint8_t type = bytes[VrGame::FormType];

        // Unplayable armour and weapons (a creature's own) are not shown
        if (g.playable && (type == VrGame::FormTypeArmor || type == VrGame::FormTypeWeapon)) {
          double playable = 1.0;

          if (vrNvseNumber(g.playable, form, playable) && playable == 0.0)
            continue;
        }

        std::string name = VrGameAmmo::name(bytes);

        if (name.empty())
          continue;

        auto same = std::find_if(rows.begin(), rows.end(), [bytes] (const Row& r) { return r.form == bytes; });

        if (same != rows.end()) {
          same->count += int32_t(count);
          continue;
        }

        Row row;
        row.form  = bytes;
        row.count = int32_t(count);
        row.name  = name;

        double v = 0.0;

        if (g.weight && vrNvseNumber(g.weight, form, v))
          row.weight = float(v);

        if (g.value && vrNvseNumber(g.value, form, v))
          row.value = float(v);

        rows.push_back(row);
      }
    }

    std::sort(rows.begin(), rows.end(), [] (const Row& a, const Row& b) { return lower(a.name) < lower(b.name); });
    m_rows = std::move(rows);

    // The selection follows its item
    int32_t sel = -1;

    for (int32_t i = 0; i < int32_t(m_rows.size()); i++) {
      if (m_rows[i].form == m_selForm) {
        sel = i;
        break;
      }
    }

    if (sel < 0 && !m_rows.empty())
      sel = std::clamp(m_sel, 0, int32_t(m_rows.size()) - 1);

    scrollTo(m_rows.empty() ? -1 : sel);

    // The title and the player's weight
    // (by xNVSE's name of the base: the game's inventory name is for items)
    uintptr_t base = read<uintptr_t>(m_target + VrGame::RefBaseForm);
    m_title.clear();

    if (base && g.name)
      vrNvseString(g.name, reinterpret_cast<void*>(base), m_title);

    if (m_title.empty())
      m_title = "Container";

    void* self = *reinterpret_cast<void* const*>(VrGame::Player);
    double carried = -1.0, carryMax = -1.0;

    if (g.carried && g.carryMax && self && vrNvseNumber(g.carried, self, carried) && vrNvseNumber(g.carryMax, self, carryMax)) {
      m_carried  = float(carried);
      m_carryMax = float(carryMax);
    }
  }


  void VrLootPanel::scrollTo(int32_t sel) {
    int32_t n = int32_t(m_rows.size());
    m_sel     = n ? std::clamp(sel, 0, n - 1) : -1;
    m_selForm = m_sel >= 0 ? m_rows[m_sel].form : nullptr;

    // A.7: the selection kept in the 7 rows shown
    if (m_sel >= 0 && m_sel < m_top)
      m_top = m_sel;

    if (m_sel >= m_top + VisibleRows)
      m_top = m_sel - (VisibleRows - 1);

    m_top = std::clamp(m_top, 0, std::max(0, n - VisibleRows));
  }


  bool VrLootPanel::take(const Row& row, int32_t count) {
    if (!row.form || count < 1)
      return false;

    bool ok = vrNvseRunRefRefNumber(g.take, reinterpret_cast<void*>(m_target), row.form, float(count));

    if (m_logs < 60) {
      m_logs++;
      Logger::info(str::format("VR: Loot panel: took ", count, " '", row.name, "'", ok ? "" : " (the script FAILED)"));
    }

    m_rebuild = true;
    return ok;
  }


  void VrLootPanel::takeAll() {
    std::vector<Row> rows = m_rows;

    for (const Row& row : rows)
      take(row, row.count);
  }


  void VrLootPanel::open() {
    if (m_logs < 60) {
      m_logs++;
      Logger::info("VR: Loot panel: A held, the game's own container menu opened");
    }

    vrNvseRun(g.open, reinterpret_cast<void*>(m_target));
  }


  void VrLootPanel::haptic(VrHand hand, float amplitude, int64_t ms) {
    m_backend.applyHaptic(hand, amplitude, ms * 1'000'000);
  }


  void VrLootPanel::controls(const VrLootInput& in, uint64_t now) {
    float x = in.x, y = in.y;
    bool takeEdge = in.take && !m_prevTake;
    bool allEdge  = in.takeAll && !m_prevAll;
    bool pickerAtStart = m_picker;
    int32_t n = int32_t(m_rows.size());

    // The list (A.8), the picker closed: up the item before, down the next
    if (!m_picker && std::fabs(y) > std::fabs(x)) {
      int32_t dir = y > StickPast ? -1 : (-y > StickPast ? 1 : 0);

      if (dir && !(dir == m_lastDir && now < m_next) && n > 0) {
        int32_t s = std::clamp(std::max(m_sel, 0) + dir, 0, n - 1);

        if (s != m_sel) {
          scrollTo(s);
          m_dirty = true;
          haptic(VrHand::Right, 0.12f, 15);
        }

        m_next = now + (dir != m_lastDir ? FirstStep : NextStep);
      }

      m_lastDir = dir;
    } else {
      m_lastDir = 0;
    }

    // The amount picker
    if (m_picker) {
      if (m_sel < 0 || m_rows[m_sel].form != m_pickerForm) {
        m_picker = false;
        m_dirty  = true;
      }
    }

    if (m_picker) {
      if (std::fabs(x) > std::fabs(y) && std::fabs(x) > StickPast) {
        int32_t dir = x > 0.0f ? 1 : -1;

        if (dir != m_hDir) {
          m_hStart = now;
          m_hNext  = 0;
        }

        if (now >= m_hNext) {
          int32_t step = now - m_hStart < AmountTens ? 1 : 10;
          int32_t amount = std::clamp(m_amount + step * dir, 1, m_amountMax);

          if (amount != m_amount) {
            m_amount = amount;
            m_dirty  = true;
            haptic(VrHand::Right, 0.12f, 15);
          }

          m_hNext = now + (dir != m_hDir ? FirstStep : AmountNext);
        }

        m_hDir = dir;
      } else {
        m_hDir = 0;
      }

      if (std::fabs(y) > std::fabs(x) && std::fabs(y) > StickPast) {
        int32_t dir = y > 0.0f ? -1 : 1;

        if (dir != m_vDir) {
          int32_t row = std::clamp(m_pickerRow + dir, 0, 1);

          if (row != m_pickerRow) {
            m_pickerRow = row;
            m_dirty     = true;
            haptic(VrHand::Right, 0.12f, 15);
          }
        }

        m_vDir = dir;
      } else {
        m_vDir = 0;
      }

      if (takeEdge) {
        if (m_pickerRow == 0 && m_sel >= 0)
          take(m_rows[m_sel], m_amount);

        m_picker = false;
        m_used   = true;
        m_dirty  = true;
        haptic(m_hand, 0.4f, 40);
      } else if (allEdge) {
        m_picker = false;
        m_dirty  = true;
        haptic(m_hand, 0.2f, 30);
      }

      m_prevTake = in.take;
      m_prevAll  = in.takeAll;

      if (!in.take)
        m_pressStart = 0;

      return;
    }

    // A: a tap takes, held opens the game's menu
    if (takeEdge) {
      m_pressStart = now;
      m_used       = false;
    }

    if (in.take) {
      if (m_pressStart && !m_used && now - m_pressStart >= HoldToOpen) {
        m_used = true;
        open();
        haptic(m_hand, 0.4f, 40);
      }
    } else if (m_prevTake && m_pressStart && !m_used && m_sel >= 0) {
      const Row& row = m_rows[m_sel];
      auto formId = VrGameMemory::readable(reinterpret_cast<uintptr_t>(row.form), 0x10)
        ? read<uint32_t>(reinterpret_cast<uintptr_t>(row.form) + FormId) : 0;

      if (formId == CapsFormId || row.weight == 0.0f) {
        take(row, row.count);
        haptic(m_hand, 0.4f, 40);
      } else if (row.count > AskPast) {
        m_picker     = true;
        m_pickerForm = row.form;
        m_amountMax  = row.count;
        m_amount     = row.count;
        m_pickerRow  = 0;
        m_hDir       = 0;
        m_vDir       = 0;
        m_dirty      = true;
        haptic(m_hand, 0.2f, 30);
      } else {
        take(row, 1);
        haptic(m_hand, 0.4f, 40);
      }
    }

    // 07/11: B tapped closes the panel, held half a second takes all (the press that opened it counts for neither)
    if (allEdge) {
      m_bStart = now;
      m_bUsed  = pickerAtStart;   // B cancelling the picker closes nothing
    }

    if (in.takeAll && m_bStart && !m_bUsed && now - m_bStart >= 500 && n > 0) {
      m_bUsed = true;
      takeAll();
      haptic(m_hand, 0.4f, 40);
    } else if (!in.takeAll && m_prevAll && m_bStart && !m_bUsed && !m_picker) {
      m_open = false;
      haptic(m_hand, 0.2f, 30);

      if (m_logs < 60) {
        m_logs++;
        Logger::info("VR: Loot panel: closed by B");
      }
    }

    if (!in.takeAll)
      m_bStart = 0;

    if (!in.take)
      m_pressStart = 0;

    m_prevTake = in.take;
    m_prevAll  = in.takeAll;
  }


  bool VrLootPanel::update(const VrLootInput& in) {
    uint64_t now = GetTickCount64();
    uintptr_t target = in.allowed ? lootable(in.target, now) : 0;

    if (target != m_target || (target && in.hand != m_hand)) {
      // A new target: nothing carried over, a press made before it does not count (A.3)
      m_target     = target;
      m_hand       = in.hand;
      m_rows.clear();
      m_sel        = -1;
      m_top        = 0;
      m_selForm    = nullptr;
      m_picker     = false;
      m_rebuild    = true;
      m_used       = true;
      m_pressStart = 0;
      m_prevTake   = in.take;
      m_prevAll    = in.takeAll;
      m_lastDir    = 0;
      m_dirty      = true;
      m_open       = false;
      m_bStart     = 0;

      if (target && m_logs < 60) {
        m_logs++;
        Logger::info(str::format("VR: Loot panel: pointing at a ", read<uint8_t>(read<uintptr_t>(target + VrGame::RefBaseForm) + VrGame::FormType) == TypeContainer
          ? "container" : "body", " (", in.hand == VrHand::Left ? "left" : "right", " hand)"));
      }
    }

    if (!m_target) {
      hide();
      return false;
    }

    // 07/11 (user: "it keeps showing; only when I press B to open it"): closed, B pressed while pointing at it opens it
    // (that press neither jumps nor takes all); until then the game keeps its prompt and its inputs
    if (!m_open) {
      bool openEdge = in.takeAll && !m_prevAll;
      m_prevAll  = in.takeAll;
      m_prevTake = in.take;

      if (!openEdge) {
        hide();
        return false;
      }

      m_open    = true;
      m_bStart  = now;
      m_bUsed   = true;
      m_rebuild = true;
      m_dirty   = true;
      haptic(m_hand, 0.2f, 30);

      if (m_logs < 60) {
        m_logs++;
        Logger::info("VR: Loot panel: opened by B");
      }
    }

    if (m_rebuild || now >= m_rebuildAt) {
      bool first = m_rows.empty() && m_sel < 0;
      rebuild(now);

      if (first && m_logs < 60) {
        m_logs++;
        Logger::info(str::format("VR: Loot panel: '", m_title, "', ", m_rows.size(), " items"));
      }
    }

    controls(in, now);

    if (!m_open) {
      hide();
      return true;
    }

    if (m_rebuild)
      rebuild(now);

    if (m_dirty && (!m_drawn || now - m_drawnAt >= DrawAgain)) {
      paint();
      m_drawnAt = now;
    }

    return true;
  }


  void VrLootPanel::paint() {
    if (m_failed)
      return;

    const VrPaintFont* font = m_images.font();
    VrColour colour = VrGameImages::hudColour();
    colour.a = 1.0f;
    float w = float(ImageWidth);
    m_list.clear();

    if (!font) {
      m_dirty = false;
      return;
    }

    float k = 22.0f / std::max(font->metrics.lineHeight(), 1.0f);
    int32_t n = int32_t(m_rows.size());
    int32_t shown = m_picker ? 6 : std::clamp(n, 1, VisibleRows);
    float infoBase = RowsTop + float(shown) * RowHeight + 22.0f;
    float footBase = infoBase + (m_picker ? 6.0f : 32.0f);
    float bottom   = footBase + 12.0f;

    // A faint ground, the outline in the HUD's colour
    m_list.fillRect(0.0f, 0.0f, w, bottom, VrColour { 0.0f, 0.0f, 0.0f, 0.35f });
    m_list.fillRect(0.0f, 0.0f, w, 2.0f, colour);
    m_list.fillRect(0.0f, bottom - 2.0f, w, bottom, colour);
    m_list.fillRect(0.0f, 0.0f, 2.0f, bottom, colour);
    m_list.fillRect(w - 2.0f, 0.0f, w, bottom, colour);

    // The title and the player's weight (A.10)
    std::string weight = m_carryMax > 0.0f ? "WG " + number(m_carried) + "/" + number(m_carryMax) : std::string();
    float weightWidth = weight.empty() ? 0.0f : VrPaintList::measureText(*font, weight, k);
    m_list.drawText(*font, fit(*font, m_title, k, w - weightWidth - 40.0f), 14.0f, 30.0f, k, colour);

    if (!weight.empty())
      m_list.drawText(*font, weight, w - 14.0f - weightWidth, 30.0f, k, colour);

    m_list.fillRect(10.0f, 38.0f, w - 10.0f, 40.0f, premultiplied(colour, 0.6f));

    if (m_picker && m_sel >= 0) {
      // How many (A.10)
      const Row& row = m_rows[m_sel];
      m_list.drawTextBlock(*font, row.name, 0.5f * w, RowsTop + 18.0f, w - 40.0f, k, 0.6f * k, 1, colour);
      m_list.drawTextBlock(*font, "How many?", 0.5f * w, RowsTop + 48.0f, w - 40.0f, k, 0.6f * k, 1, colour);
      m_list.drawTextBlock(*font, std::to_string(m_amount) + " / " + std::to_string(m_amountMax), 0.5f * w, RowsTop + 84.0f,
        w - 40.0f, 1.4f * k, 0.6f * k, 1, colour);

      const char* labels[2] = { "Select", "Cancel" };

      for (int32_t i = 0; i < 2; i++) {
        float top = RowsTop + 110.0f + float(i) * 34.0f;

        if (i == m_pickerRow)
          m_list.fillRect(0.25f * w, top, 0.75f * w, top + 28.0f, premultiplied(colour, 0.35f));

        m_list.drawTextBlock(*font, labels[i], 0.5f * w, top + 14.0f, 0.5f * w, k, 0.6f * k, 1, colour);
      }

      m_list.drawText(*font, "A Confirm", 14.0f, footBase, k, colour);
      std::string back = "B Cancel";
      m_list.drawText(*font, back, w - 14.0f - VrPaintList::measureText(*font, back, k), footBase, k, colour);
    } else {
      // The rows: the name (and how many), the selection lit; a bar of where the 7 rows are in the list
      if (!n)
        m_list.drawText(*font, "Empty", 16.0f, RowsTop + 21.0f, k, colour);

      for (int32_t r = 0; r < VisibleRows && m_top + r < n; r++) {
        const Row& row = m_rows[m_top + r];
        float top = RowsTop + float(r) * RowHeight;

        if (m_top + r == m_sel)
          m_list.fillRect(8.0f, top, w - 26.0f, top + RowHeight - 2.0f, premultiplied(colour, 0.35f));

        std::string count = row.count > 1 ? std::to_string(row.count) : std::string();
        float countWidth = count.empty() ? 0.0f : VrPaintList::measureText(*font, count, k);
        m_list.drawText(*font, fit(*font, row.name, k, w - 60.0f - countWidth), 16.0f, top + 21.0f, k, colour);

        if (!count.empty())
          m_list.drawText(*font, count, w - 32.0f - countWidth, top + 21.0f, k, colour);
      }

      if (n > VisibleRows) {
        float trackTop = RowsTop, trackBottom = RowsTop + VisibleRows * RowHeight - 2.0f;
        float span = trackBottom - trackTop;
        float thumbTop = trackTop + span * float(m_top) / float(n);
        float thumbBottom = trackTop + span * float(m_top + VisibleRows) / float(n);
        m_list.fillRect(w - 20.0f, trackTop, w - 16.0f, trackBottom, premultiplied(colour, 0.3f));
        m_list.fillRect(w - 21.0f, thumbTop, w - 15.0f, thumbBottom, colour);
      }

      // The item's weight and value, then the buttons
      if (m_sel >= 0) {
        const Row& row = m_rows[m_sel];
        m_list.drawText(*font, "WG " + number(row.weight), 16.0f, infoBase, k, colour);
        std::string value = "VAL " + number(row.value * float(row.count));
        m_list.drawText(*font, value, w - 32.0f - VrPaintList::measureText(*font, value, k), infoBase, k, colour);
      }

      std::string hints[3] = { "A Take", "A (hold) Open", "B Close, (hold) All" };

      if (!n)
        hints[0] = hints[2] = std::string();

      m_list.drawText(*font, hints[0], 14.0f, footBase, k * 0.9f, colour);
      m_list.drawTextBlock(*font, hints[1], 0.5f * w, footBase - 7.0f, 0.4f * w, k * 0.9f, 0.6f * k, 1, colour);

      if (!hints[2].empty())
        m_list.drawText(*font, hints[2], w - 14.0f - VrPaintList::measureText(*font, hints[2], k * 0.9f), footBase, k * 0.9f, colour);
    }

    if (!m_panel.paint(m_list)) {
      Logger::err("VR: Failed to draw the loot panel, it is not shown");
      m_failed = true;
      hide();
      return;
    }

    m_drawn = true;
    m_dirty = false;
  }


  bool VrLootPanel::targetMiddle(VrVector3& at) const {
    using Get3DFn = uintptr_t (__fastcall*)(uintptr_t reference, void* unused);

    if (!m_target || !VrGameMemory::readable(m_target, 8))
      return false;

    uintptr_t vtable = read<uintptr_t>(m_target);
    uintptr_t root = reinterpret_cast<Get3DFn>(read<uintptr_t>(vtable + VrGame::RefGet3DSlot))(m_target, nullptr);

    if (!root)
      return false;

    // 07/11 (user, a print: the panel far off on the floor past the body): a body's 3D bound stays where it stood while
    // its ragdoll lies elsewhere; at its chest (Spine2, else its pelvis) as MODWVR's (A.11)
    uintptr_t chest = vrFindGameObject(root, "Bip01 Spine2", 64);

    if (!chest)
      chest = vrFindGameObject(root, "Bip01 Pelvis", 64);

    uintptr_t bound = read<uintptr_t>(root + VrGame::ObjectWorldBound);

    if (chest)
      at = read<VrVector3>(chest + VrGame::ObjectWorldTranslation);
    else if (bound && VrGameMemory::readable(bound, 16) && read<float>(bound + 0xC) > 0.0f)
      at = read<VrVector3>(bound);
    else
      at = read<VrVector3>(root + VrGame::ObjectWorldTranslation);

    return std::isfinite(at.x) && std::isfinite(at.y) && std::isfinite(at.z);
  }


  void VrLootPanel::show(const VrPose& head, const VrVector3& middle, const VrPose* ray) {
    if (m_failed || !m_drawn)
      return;

    // A.11: where the pointing hand's ray passes nearest the target's middle, facing the eyes, upright
    VrVector3 at = middle;

    if (ray) {
      VrVector3 way = vrRotate(ray->orientation, VrVector3 { 0.0f, 0.0f, -1.0f });
      float along = std::max(0.0f, vrDot(middle - ray->position, way));
      at = ray->position + way * along;
    }

    float distance = vrLength(at - head.position);

    if (!std::isfinite(distance) || distance < 0.05f) {
      m_panel.hide();
      return;
    }

    VrPose pose = vrComputePanelPoseTowards(head, at, distance, MaxPitch);
    pose.position = at;
    m_panel.show(pose, PanelWidth);
  }


  void VrLootPanel::hide() {
    m_panel.hide();
  }

}
