#pragma once

#include <cstdint>
#include <vector>

#include <d3d9.h>

#include "vr_types.h"
#include "vr_game_camera.h"

namespace dxvk {

  /**
   * \brief 23/11 (the user: MODWVR's gore as his prints show it): MODWVR 1.1.7's body map, ported (C:\src\fnv-re\modwvr-gore-port.md
   *    section 10): the blood painted into a virtual texture in each skinned piece's REST space (cubes of 4.339 units, 6 facing
   *    pages each, quarter tiles of 31 px + a ring in an atlas of 33 px tiles; colour and aux atlases A8R8G8B8, page table 4096 wide,
   *    tile table 512x512), painted by its own shaders ('body paint', 'body height', 'body height flat', 'body hole', 'body table')
   *    and drawn over the skin by its 'body skin' / 'body blood' pass after the world (our body) and after the first-person pass
   *    (our arms as drawn). The shaders are MODWVR's own HLSL, compiled with d3dcompiler_47 as it does.
   */
  struct VrBodyMapVertex {
    VrVector3 rest;          // the piece's rest (bind) space, game units
    float     u = 0.0f, v = 0.0f;
    float     c0 = 0.0f, c1 = 0.0f, c2 = 0.0f;
    float     thr = -1.0f;   // < 0: the call's f0
  };

  void vrBodyMapSetDevice(IDirect3DDevice9* device);

  /// 05/12 (perf-0512 round 2): the body map's shaders and pictures made now (once; a load / main menu frame), not at the first wound
  void vrBodyMapWarmup();

  /// The piece of a skinned geometry (registered on first use, MODWVR's 0x1058C800); -1 when it cannot carry a map
  int32_t vrBodyMapPiece(uintptr_t geometry, bool firstPerson);

  /// MODWVR's triangle painter (0x10585F30): mode 0 colour + height, 1 height only (code 0x30: flat), 2 the hole (aux g b a)
  void vrBodyMapPaint(int32_t piece, const VrBodyMapVertex tri[3], const VrVector3& restNormal, int32_t mode, int32_t code,
    float f0, float f1, uint32_t extra);

  /// MODWVR's stamp ids (0x105274C0): kind 0 entry, 1 exit, 3..7 the energy kinds and fire, other slash0
  int32_t vrBodyMapStampId(int32_t kind, int32_t variant);

  /// Per eye: our body's blood after the world (the game's camera of the eye), our arms' after the first-person pass (the camera
  /// moved back by the first-person model's draw shift)
  void vrBodyMapDrawWorld(const VrGameCameraState& camera);
  void vrBodyMapDrawFirstPerson(const VrGameCameraState& eyeCamera, const VrGameCameraState* armsCamera);

  /// 23/11: the first-person model just placed for an eye (VrWeaponHand::updateHook, the pose the game skins the arms with): its
  /// pieces' bones kept, moved into the world by the draw shift; \p hand the drawn wrists for the proof
  void vrBodyMapFirstPersonDrawn(const VrVector3& shift, const bool hasHand[2], const VrVector3 hand[2]);

  /// Painted blood on us: how many pieces carry it
  uint32_t vrBodyMapPieces();

  /// 23/11: a one-time readback of the next paint's new tiles (the stamp's coverage logged); at most 3 times
  void vrBodyMapDiagnoseNext();

  /// 23/11: everything let go, the atlases cleared on the next draw (as MODWVR's reset 0x10588600 on a load)
  void vrBodyMapClear();

  /// 23/11: MODWVR's blood in the air (a drop or a joined piece of a stream: its centre, its long axis in the world, half its
  /// length and width, game units; its blood type) and its stains (a quad: centre, half axes, its atlas cell's corner)
  struct VrBloodDrop { VrVector3 centre, axis; float halfLen = 0.0f, halfW = 0.0f; int32_t type = 0; };
  struct VrBloodStain { VrVector3 centre, ax, ay; float u0 = 0.0f, v0 = 0.0f; int32_t type = 0; };

  void vrBloodSetDrops(const std::vector<VrBloodDrop>& drops);
  void vrBloodAddStain(const VrBloodStain& stain);
  void vrBloodClear();
  /// Per eye, after the world (the body map's pass)
  void vrBloodDrawWorld(const VrGameCameraState& camera);

}
