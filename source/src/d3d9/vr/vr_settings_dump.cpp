#include <chrono>
#include <string>
#include <vector>

#include <windows.h>

#include "../d3d9_device.h"

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_game_memory.h"
#include "vr_settings_dump.h"
#include "vr_settings_dump_core.h"

// 10/12: see the header. The core (vr_settings_dump_core.h, shared with the add-on that runs beside the MODWVR) holds the reading; this file
// gives it the log, the readable check, the DXVK device and DXVK's own counters.

namespace dxvk {

  namespace {

    bool g_enabled = true;
    sdump::Scheduler g_scheduler;

    // What only this build has: DXVK's configuration that decides the picture and its own counters (no game side to compare with: the add-on's
    // log has the same RENDER lines from the game's own D3D9)
    void dxvkLines(IDirect3DDevice9* device, std::vector<std::string>& L) {
      if (!device)
        return;

      auto* dev = static_cast<D3D9DeviceEx*>(device);
      const D3D9Options* o = dev->GetOptions();
      L.push_back(str::format("RENDER dxvk_options sampler_anisotropy=", o->samplerAnisotropy, " sampler_lod_bias=", o->samplerLodBias, " present_interval=", o->presentInterval,
        " max_frame_rate=", o->maxFrameRate));

      const Rc<DxvkDevice>& dxvk = dev->GetDXVKDevice();
      DxvkStatCounters stats = dxvk->getStatCounters();
      L.push_back(str::format("RENDER dxvk_counters draw_calls=", stats.getCtr(DxvkStatCounter::CmdDrawCalls), " render_passes=", stats.getCtr(DxvkStatCounter::CmdRenderPassCount),
        " pipelines_graphics=", stats.getCtr(DxvkStatCounter::PipeCountGraphics), " pipelines_library=", stats.getCtr(DxvkStatCounter::PipeCountLibrary),
        " pipelines_compute=", stats.getCtr(DxvkStatCounter::PipeCountCompute)));

      DxvkMemoryFileStats files = dev->GetAllocator()->getStats();
      constexpr double MB = 1024.0 * 1024.0;
      L.push_back(str::format("RENDER dxvk_texture_system_copies allocated_mb=", uint32_t(double(files.memoryAllocated) / MB), " used_mb=", uint32_t(double(files.memoryUsed) / MB)));

      uint32_t heaps = dxvk->adapter()->memoryProperties().memoryHeapCount;

      for (uint32_t h = 0; h < heaps && h < 2; h++) {
        DxvkMemoryStats mem = dxvk->getMemoryStats(h);
        L.push_back(str::format("RENDER dxvk_gpu_heap", h, " used_mb=", uint32_t(double(mem.memoryUsed) / MB), " allocated_mb=", uint32_t(double(mem.memoryAllocated) / MB)));
      }
    }

  }


  void vrSettingsDumpConfigure(bool enabled) {
    g_enabled = enabled;
  }


  void vrSettingsDumpFrame(IDirect3DDevice9* device, bool inWorld, bool inGame, bool inVehicle, float dt) {
    if (!g_enabled)
      return;

    g_scheduler.frame(inWorld, inGame, inVehicle, dt, [&](uint32_t id, const char* reason, double seconds) {
      auto began = std::chrono::steady_clock::now();
      sdump::Env env;
      env.who      = "FNVVR";
      env.device   = device;
      env.readable = [](uintptr_t a, size_t n) { return VrGameMemory::readableNow(a, n); };
      env.extra    = [device](std::vector<std::string>& L) { dxvkLines(device, L); };

      std::vector<std::string> lines = sdump::collect(env, id, reason, seconds);

      for (const std::string& line : lines)
        Logger::info(line);

      Logger::info(str::format("SETTINGS-DUMP took ", std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count(), " ms (id=", id, ")"));
    });
  }

}
