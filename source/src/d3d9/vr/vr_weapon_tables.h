#pragma once

#include <cstdint>
#include <string>

#include "../d3d9_include.h"

#include "vr_weapon_tables_parse.h"

namespace dxvk {

  /**
   * \brief 05/12 (user: "take these modifications and do them in our mod"; C:/src/fnv-re/weapon-extender-analise.md): the per-weapon
   *    tables of the MODWVR Weapon Extender (weapons.d, scopes.d), so that a weapon pack's patch made for it works with FNVVR unchanged
   *
   * Read once, at the first weapon looked at: every 'Data\NVSE\Plugins\<folder>\weapons.d\*.txt' and '...\scopes.d\*.txt' (any folder
   * that has them), then FNVVR's own 'Data\fnvvr\weapons.d' / 'Data\fnvvr\scopes.d' (read last, so they win), each table in the order of
   * the files' names; the grammar in vr_weapon_tables_parse.h. Keyed by the weapon's editor id in lower case (the model root's name
   * 'Weapon <EditorID> (<FormID>)', as the lens rows are) and, for scopes.d, its ExtraWeaponModFlags.
   *
   * Used by FNVVR now: scopereticle=<dds|none> (the scope's reticle, d3d9.vrScopeTableReticle), scopecone=<degrees> and scopehideopen=1
   * (d3d9.vrWeaponTables), scopes.d's lens rows before FNVVR's and MODWVR's own (d3d9.vrScopeFileRows). The other keys are kept and named
   * in the log ('kept, not used by FNVVR'). Logs: 'VR: Weapon tables:' (the files read, every line refused and why, once per weapon what
   * was applied from where).
   */
  void vrWeaponTablesConfigure(bool tables, bool reticle, bool fileRows);
  bool vrWeaponTablesOn();
  bool vrScopeTableReticleOn();
  bool vrScopeFileRowsOn();

  /// The weapons.d row of a weapon (its editor id in lower case), or nothing; reads the tables the first time
  const vrtables::WeaponRow* vrWeaponTableRow(const std::string& editorId);

  /// A key's value in a row (the key in lower case), or nothing
  const vrtables::KeyValue* vrWeaponTableKey(const vrtables::WeaponRow* row, const char* key);

  /// The scopes.d row of a weapon and its mods (0..7), or nothing (also with d3d9.vrScopeFileRows off)
  const vrtables::ScopeRow* vrWeaponTableScopeRow(const std::string& editorId, uint32_t mask);

  /**
   * \brief Once per weapon (its form): what the tables give it and what FNVVR applied, from which file and line
   *
   * \p lensUsed: the scopes.d row the scope took (nothing: none, or none used); \p lensNodeMissing: its row's node was not in the model.
   */
  void vrWeaponTablesNoteWeapon(const void* form, const char* name, const std::string& editorId, uint32_t mask,
    const vrtables::ScopeRow* lensUsed, bool lensNodeMissing);

  /**
   * \brief The texture of a scopereticle= path (under Data, loose files only): DXT1/3/5 or 32-bit with alpha, read once per path and
   *    device; nothing when it is not there or not readable (logged once: the scope keeps FNVVR's own reticle)
   */
  IDirect3DTexture9* vrWeaponTablesReticle(IDirect3DDevice9* device, const char* path);

}
