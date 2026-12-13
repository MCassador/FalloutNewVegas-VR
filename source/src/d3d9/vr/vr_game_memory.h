#pragma once

#include <cstddef>
#include <cstdint>

#ifdef _MSC_VER
#include <intrin.h>
#endif

/**
 * \brief Address the current function returns to
 *
 * Tells the game's callers of a hooked function apart. Only valid in the
 * hook itself, which the game calls through a pointer, so it is never
 * inlined.
 */
#ifdef _MSC_VER
#define VR_RETURN_ADDRESS() reinterpret_cast<uintptr_t>(_ReturnAddress())
#else
#define VR_RETURN_ADDRESS() reinterpret_cast<uintptr_t>(__builtin_return_address(0))
#endif

namespace dxvk {

  /**
   * \brief Patches code in the host executable
   *
   * The VR layer lives inside d3d9.dll, which is loaded into the game's
   * process, so game code is reached by address. Every patch is checked
   * against the bytes it expects first, so that a different executable
   * version is left untouched instead of crashing.
   */
  class VrGameMemory {

  public:

    /**
     * \brief Checks that memory is readable and holds the given bytes
     *
     * \param [in] address Start of the range
     * \param [in] bytes Expected content
     * \param [in] size Number of bytes
     */
    static bool matches(
            uintptr_t             address,
      const uint8_t*              bytes,
            size_t                size);

    /**
     * \brief 07/11: exactly those bytes in memory, for code about to be overwritten or copied. matches() also takes
     *    a function another plugin rewrote (lStewieAl's Engine Optimizations) and a call another plugin hooked
     */
    static bool matchesExact(
            uintptr_t             address,
      const uint8_t*              bytes,
            size_t                size);

    /**
     * \brief Checks that memory is committed and readable
     */
    static bool readable(
            uintptr_t             address,
            size_t                size);

    /**
     * \brief The same, asked of the system now: readable() remembers a region for some frames, too long for what the
     *    game may free meanwhile (a reference, a part cut off)
     */
    static bool readableNow(
            uintptr_t             address,
            size_t                size);

    /**
     * \brief 27/10: VirtualQuery's calls by the checks and their time (ms) since the last call, then reset
     */
    static void takeQueryStats(uint32_t& calls, double& ms);

    /**
     * rief 18/11: VirtualQuery's calls (readable and readableNow), their time and the longest one (ms) since the
     *    last call, then reset; for the hand block's hitch probe
     */
    static void takeProbeQueryStats(uint32_t& calls, double& ms, double& longest);

    /**
     * \brief 27/10: the regions the checks found are kept for a frame only; a new frame
     */
    static void newFrame();

    /**
     * \brief Checks that a relative call instruction reaches a function
     *
     * \param [in] site Address of a 5-byte call (opcode E8)
     * \param [in] target Function the call must reach
     */
    static bool callsTo(
            uintptr_t             site,
            uintptr_t             target);

    /**
     * \brief Reads the function a relative call instruction reaches
     *
     * \param [in] site Address of a 5-byte call (opcode E8)
     * \param [out] target Function the call reaches
     * \returns \c false if there is no such call at the site
     */
    static bool callTarget(
            uintptr_t             site,
            uintptr_t*            target);

    /**
     * \brief 27/10: replaces a few bytes of the game's code, if they are the expected ones
     *
     * \param [in] address Start of the bytes
     * \param [in] expected Their current content
     * \param [in] bytes The new content
     * \param [in] size Number of bytes
     * \returns \c true if they matched and were replaced
     */
    static bool replaceBytes(
            uintptr_t             address,
      const uint8_t*              expected,
      const uint8_t*              bytes,
            size_t                size);

    /**
     * \brief Redirects a relative call instruction
     *
     * \param [in] site Address of a 5-byte call (opcode E8)
     * \param [in] expectedTarget Function the call must currently reach
     * \param [in] newTarget Function to call instead
     * \returns \c true if the call matched and was redirected
     */
    static bool redirectCall(
            uintptr_t             site,
            uintptr_t             expectedTarget,
      const void*                 newTarget);

    /**
     * \brief Replaces an entry of a virtual function table
     *
     * \param [in] slot Address of the table entry
     * \param [in] expectedTarget Function the entry must currently hold
     * \param [in] newTarget Function to store instead
     * \returns \c true if the entry matched and was replaced
     */
    static bool redirectVirtual(
            uintptr_t             slot,
            uintptr_t             expectedTarget,
      const void*                 newTarget);

    /**
     * \brief 26/10: replaces an entry of a virtual function table, also after a plugin took it over
     *
     * \param [in] slot Address of the table entry
     * \param [in] expectedTarget The game's function
     * \param [in] newTarget Function to store instead
     * \param [out] previous What the entry held: the game's function, or a plugin's in its place (code of a module)
     * \returns \c true if the entry was replaced
     */
    static bool redirectVirtualChained(
            uintptr_t             slot,
            uintptr_t             expectedTarget,
      const void*                 newTarget,
            uintptr_t*            previous);

  };

}
