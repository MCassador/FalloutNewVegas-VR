#include "sync_scoped.h"

namespace dxvk::sync {

  void (*g_contestedLockHook)(int64_t ticks, uint32_t owner) = nullptr;

  ScopedDeviceGuard ScopedDeviceLock::lockContested(uint32_t threadId) {
    // 21/11 (FNVVR, diagnostic): how long the spin took, and who held the lock
    LARGE_INTEGER start = { };
    uint32_t owner = m_owner.load(std::memory_order_relaxed);

    if (g_contestedLockHook)
      QueryPerformanceCounter(&start);

    // Spin until we can take ownership of the lock.
    sync::spin(2000, [this, threadId] {
      uint32_t expected = 0u;
      return m_owner.compare_exchange_weak(expected, threadId, std::memory_order_acquire);
    });

    if (g_contestedLockHook) {
      LARGE_INTEGER end = { };
      QueryPerformanceCounter(&end);
      g_contestedLockHook(end.QuadPart - start.QuadPart, owner);
    }

    return ScopedDeviceGuard(this);
  }

}
