// FNVVR: AMD's FSR 2 Vulkan backend calls a few instance-level Vulkan functions by name; DXVK loads the Vulkan loader
// at run time instead of linking it, so these forward to the loader DXVK already has in the process.

#include <windows.h>

#include <vulkan/vulkan.h>

namespace {

  PFN_vkVoidFunction loaderFunction(const char* name) {
    static HMODULE loader = GetModuleHandleA("vulkan-1.dll");

    if (!loader)
      loader = GetModuleHandleA("vulkan-1.dll");

    if (!loader)
      return nullptr;

    static auto getInstanceProc = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
      reinterpret_cast<void*>(GetProcAddress(loader, "vkGetInstanceProcAddr")));
    return getInstanceProc ? getInstanceProc(VK_NULL_HANDLE, name) : nullptr;
  }

  template<typename Fn>
  Fn loaderExport(const char* name) {
    static HMODULE loader = GetModuleHandleA("vulkan-1.dll");
    return loader ? reinterpret_cast<Fn>(reinterpret_cast<void*>(GetProcAddress(loader, name))) : nullptr;
  }

}

extern "C" {

  VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetDeviceProcAddr(VkDevice device, const char* name) {
    static auto fn = loaderExport<PFN_vkGetDeviceProcAddr>("vkGetDeviceProcAddr");
    return fn ? fn(device, name) : nullptr;
  }

  VKAPI_ATTR VkResult VKAPI_CALL vkEnumerateDeviceExtensionProperties(VkPhysicalDevice physicalDevice,
      const char* layerName, uint32_t* count, VkExtensionProperties* properties) {
    static auto fn = loaderExport<PFN_vkEnumerateDeviceExtensionProperties>("vkEnumerateDeviceExtensionProperties");
    return fn ? fn(physicalDevice, layerName, count, properties) : VK_ERROR_INITIALIZATION_FAILED;
  }

  VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceMemoryProperties(VkPhysicalDevice physicalDevice,
      VkPhysicalDeviceMemoryProperties* properties) {
    static auto fn = loaderExport<PFN_vkGetPhysicalDeviceMemoryProperties>("vkGetPhysicalDeviceMemoryProperties");
    if (fn)
      fn(physicalDevice, properties);
  }

  VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceProperties(VkPhysicalDevice physicalDevice,
      VkPhysicalDeviceProperties* properties) {
    static auto fn = loaderExport<PFN_vkGetPhysicalDeviceProperties>("vkGetPhysicalDeviceProperties");
    if (fn)
      fn(physicalDevice, properties);
  }

  VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceProperties2(VkPhysicalDevice physicalDevice,
      VkPhysicalDeviceProperties2* properties) {
    static auto fn = loaderExport<PFN_vkGetPhysicalDeviceProperties2>("vkGetPhysicalDeviceProperties2");
    if (fn)
      fn(physicalDevice, properties);
  }

  VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceFeatures2(VkPhysicalDevice physicalDevice,
      VkPhysicalDeviceFeatures2* features) {
    static auto fn = loaderExport<PFN_vkGetPhysicalDeviceFeatures2>("vkGetPhysicalDeviceFeatures2");
    if (fn)
      fn(physicalDevice, features);
  }

}

// Kept for a function not listed above that a later FSR 2 version might ask for
PFN_vkVoidFunction vrFsr2LoaderFunction(const char* name) {
  return loaderFunction(name);
}
