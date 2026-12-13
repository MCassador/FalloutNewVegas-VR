#include <cstring>
#include <iterator>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_engine_math_stubs.h"
#include "vr_fast_math.h"
#include "vr_game_addresses.h"
#include "vr_game_memory.h"

// 25/11: FNVVR port of upstream v0.16's fast math (d3d9.vrFastMath True). Our VR source names none of these functions' code except
// MobileObject::GetCurrentAIProcess (vr_vats_aim.cpp calls it: same result) and NiPointer::operator-> (vr_crash_log.cpp reads crashes
// at its address: left as the game has it). Addresses from upstream's vr_game_addresses.h.

namespace dxvk {

  namespace VrGame {
    constexpr uintptr_t CrtFabs = 0x00EC6CDE;
    constexpr uint8_t   CrtFabsStart[] = { 0x8B, 0xFF, 0x55, 0x8B, 0xEC, 0x51, 0x51 };
    constexpr uintptr_t PointConstruct     = 0x00416870;
    constexpr uintptr_t PointAdd           = 0x00439E90;
    constexpr uintptr_t PointSubtract      = 0x00439EF0;
    constexpr uintptr_t PointScale         = 0x004A3760;
    constexpr uintptr_t MatrixPoint        = 0x004B4500;
    constexpr uintptr_t MatrixMatrix       = 0x0043F8D0;
    constexpr uintptr_t TransformTransform = 0x0062C250;
    constexpr uint8_t   PointConstructStart[]     = { 0x55, 0x8B, 0xEC, 0x51, 0x89, 0x4D, 0xFC, 0x8B };
    constexpr uint8_t   PointAddStart[]           = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x10, 0x89, 0x4D };
    constexpr uint8_t   PointSubtractStart[]      = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x10, 0x89, 0x4D };
    constexpr uint8_t   PointScaleStart[]         = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x0C, 0xD9, 0x45 };
    constexpr uint8_t   MatrixPointStart[]        = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x10, 0x89, 0x4D };
    constexpr uint8_t   MatrixMatrixStart[]       = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x28, 0x56, 0x57 };
    constexpr uint8_t   TransformTransformStart[] = { 0x55, 0x8B, 0xEC, 0x81, 0xEC, 0x80, 0x00, 0x00 };
    constexpr uintptr_t LightFrustumBound  = 0x00B9BBB0;
    constexpr uintptr_t CrtCiSqrt          = 0x00EC6040;
    constexpr uintptr_t CrtSqrt            = 0x00EC6054;
    constexpr uint8_t   LightFrustumBoundStart[]  = { 0x53, 0x55, 0x8B, 0x6C, 0x24, 0x0C, 0x56, 0x57 };
    constexpr uint8_t   CrtCiSqrtStart[]          = { 0x83, 0xEC, 0x0C, 0xDD, 0x14, 0x24, 0xE8, 0xBD };
    constexpr uint8_t   CrtSqrtStart[]            = { 0x8D, 0x54, 0x24, 0x04, 0xE8, 0x68, 0xC7, 0x00 };
    constexpr uintptr_t PointDot           = 0x004B6190;
    constexpr uintptr_t PlaneDistance      = 0x004B6160;
    constexpr uintptr_t BoundWhichSide     = 0x004B6100;
    constexpr uint8_t   PointDotStart[]           = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x08, 0x89, 0x4D };
    constexpr uint8_t   PlaneDistanceStart[]      = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x08, 0x89, 0x4D };
    constexpr uint8_t   BoundWhichSideStart[]     = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x08, 0x89, 0x4D };
    constexpr uintptr_t BoundMerge         = 0x00A7F3F0;
    constexpr uint8_t   BoundMergeStart[]         = { 0x83, 0xEC, 0x20, 0x56, 0x8B, 0xF1, 0xD9, 0x06 };
    constexpr uintptr_t CurrentProcessGetter = 0x008D8520;
    constexpr uintptr_t ProcessLevelGetter   = 0x0045CD60;
    constexpr uint8_t   CurrentProcessGetterStart[] = { 0x55, 0x8B, 0xEC, 0x51, 0x89, 0x4D, 0xFC, 0x8B, 0x45, 0xFC, 0x8B, 0x40, 0x68 };
    constexpr uint8_t   ProcessLevelGetterStart[]   = { 0x55, 0x8B, 0xEC, 0x51, 0x89, 0x4D, 0xFC, 0x8B, 0x45, 0xFC, 0x8B, 0x40, 0x28 };
  }

  namespace {

    constexpr size_t StartLength = 8;
    constexpr size_t JumpLength  = 5;

    /**
     * \brief Makes a game function jump to a replacement
     *
     * \param [in] function Address of the function
     * \param [in] start Its first StartLength bytes
     * \param [in] replacement Function with the same convention
     */
    bool redirectFunction(uintptr_t function, const uint8_t* start, engine_math::Function replacement) {
      if (!VrGameMemory::matches(function, start, StartLength))
        return false;

      uint8_t jump[JumpLength] = { 0xE9 };
      int32_t displacement = static_cast<int32_t>(
        reinterpret_cast<uintptr_t>(replacement) - (function + JumpLength));
      std::memcpy(jump + 1, &displacement, sizeof(displacement));

      return VrGameMemory::replaceBytes(function, start, jump, JumpLength);
    }

  }


  void VrFastMath::install() {
    // Why: the C runtime's fabs (cdecl, double on the stack, result in st0)
    // calls __ctrlfp twice, which stores and reloads the x87 control word
    // and flushes the pipeline each time. The profiles of a 120 Hz run
    // showed that as about 4.5 % of the game's samples.
    // How: the same function as three instructions, fld qword ptr [esp+4];
    // fabs; ret. The instruction clears the sign bit and needs no control
    // word, since the sign bit does not depend on the rounding mode.
    // The 7 bytes fit in the 7 bytes that are checked.
    const uint8_t fabsCode[] = { 0xDD, 0x44, 0x24, 0x04, 0xD9, 0xE1, 0xC3 };

    if (VrGameMemory::replaceBytes(VrGame::CrtFabs, VrGame::CrtFabsStart, fabsCode, sizeof(fabsCode)))
      Logger::info("VR: fabs of the game uses the x87 instruction");
    else
      Logger::warn("VR: fabs of the game was not found, it stays as it is");

    struct Replacement {
      const char*             name;
      uintptr_t               address;
      const uint8_t*          start;
      engine_math::Function   function;
    };

    // Why: the executable keeps these as real calls with unoptimised x87
    // code (see vr_engine_math_stubs.h for each function). A 5-byte jump to
    // a replacement is the smallest change that speeds up every caller
    // without touching them, and it is enough to dominate the call cost.
    // The order of the arithmetic is the original's, so results are the
    // same bit for bit (checked against a reference under Wine).
    const Replacement replacements[] = {
      { "NiPoint3 constructor",  VrGame::PointConstruct,     VrGame::PointConstructStart,     engine_math::PointConstruct },
      { "NiPoint3 sum",          VrGame::PointAdd,           VrGame::PointAddStart,           engine_math::PointAdd },
      { "NiPoint3 difference",   VrGame::PointSubtract,      VrGame::PointSubtractStart,      engine_math::PointSubtract },
      { "NiPoint3 scaling",      VrGame::PointScale,         VrGame::PointScaleStart,         engine_math::PointScale },
      { "NiMatrix3 by NiPoint3", VrGame::MatrixPoint,        VrGame::MatrixPointStart,        engine_math::MatrixPoint },
      { "NiMatrix3 product",     VrGame::MatrixMatrix,       VrGame::MatrixMatrixStart,       engine_math::MatrixMatrix },
      { "NiTransform product",   VrGame::TransformTransform, VrGame::TransformTransformStart, engine_math::TransformTransform },
      { "shadow light bound test", VrGame::LightFrustumBound, VrGame::LightFrustumBoundStart, engine_math::LightFrustumBound },
      { "__CIsqrt",              VrGame::CrtCiSqrt,          VrGame::CrtCiSqrtStart,          engine_math::CrtCiSqrt },
      { "sqrt",                  VrGame::CrtSqrt,            VrGame::CrtSqrtStart,            engine_math::CrtSqrt },
      { "NiPoint3 dot product",  VrGame::PointDot,           VrGame::PointDotStart,           engine_math::PointDot },
      { "NiPlane distance",      VrGame::PlaneDistance,      VrGame::PlaneDistanceStart,      engine_math::PlaneDistance },
      { "NiBound side of a plane", VrGame::BoundWhichSide,   VrGame::BoundWhichSideStart,     engine_math::BoundWhichSide },
      { "NiBound merge",         VrGame::BoundMerge,         VrGame::BoundMergeStart,         engine_math::BoundMerge },
    };

    uint32_t done = 0;

    for (const Replacement& replacement : replacements) {
      if (redirectFunction(replacement.address, replacement.start, replacement.function))
        done++;
      else
        Logger::info(str::format("VR: The game's ", replacement.name, " is not the original, it stays as it is"));
    }

    Logger::info(str::format("VR: ", done, " of ", std::size(replacements), " math functions of the game replaced"));

    // Why: these two getters only return a field, but the compiled form
    // stores ecx to the stack and reloads it (a store-forwarding delay on
    // the critical path of every caller) and they are called very often.
    // How: mov eax, [ecx+field]; ret, written over the start of the body
    // (replaceCode compares and writes the same length, so the rest of
    // the checked bytes is filled with nops, never reached).
    struct Getter {
      uintptr_t       address;
      const uint8_t*  start;
      size_t          startSize;
      uint8_t         field;
    };

    const Getter getters[] = {
      { VrGame::CurrentProcessGetter, VrGame::CurrentProcessGetterStart, sizeof(VrGame::CurrentProcessGetterStart), 0x68 },
      { VrGame::ProcessLevelGetter,   VrGame::ProcessLevelGetterStart,   sizeof(VrGame::ProcessLevelGetterStart),   0x28 },
    };

    uint32_t getterDone = 0;

    for (const Getter& getter : getters) {
      uint8_t code[16];
      std::memset(code, 0x90, sizeof(code));
      code[0] = 0x8B;
      code[1] = 0x41;
      code[2] = getter.field;
      code[3] = 0xC3;

      if (getter.startSize <= sizeof(code)
       && VrGameMemory::replaceBytes(getter.address, getter.start, code, getter.startSize))
        getterDone++;
    }

    Logger::info(str::format("VR: ", getterDone, " of ", std::size(getters), " field getters of the game replaced (NiPointer::operator-> left as it is: vr_crash_log reads crashes there)"));
  }

}
