// FNVVR (19/11): the FidelityFX SDK's Vulkan backend calls a few device functions by name; DXVK loads the Vulkan loader at
// run time instead of linking it, so these go to the device's own functions (the instance-level ones are in
// fsr2/vr_fsr2_vk_shim.cpp, shared).

#include <windows.h>

#include <vulkan/vulkan.h>

namespace {

  template<typename Fn>
  Fn deviceFunction(VkDevice device, const char* name) {
    return reinterpret_cast<Fn>(vkGetDeviceProcAddr(device, name));
  }

}

extern "C" {

  VKAPI_ATTR VkResult VKAPI_CALL vkAllocateMemory(VkDevice device, const VkMemoryAllocateInfo* info,
      const VkAllocationCallbacks* allocator, VkDeviceMemory* memory) {
    auto fn = deviceFunction<PFN_vkAllocateMemory>(device, "vkAllocateMemory");
    return fn ? fn(device, info, allocator, memory) : VK_ERROR_INITIALIZATION_FAILED;
  }

  VKAPI_ATTR VkResult VKAPI_CALL vkCreateBuffer(VkDevice device, const VkBufferCreateInfo* info,
      const VkAllocationCallbacks* allocator, VkBuffer* buffer) {
    auto fn = deviceFunction<PFN_vkCreateBuffer>(device, "vkCreateBuffer");
    return fn ? fn(device, info, allocator, buffer) : VK_ERROR_INITIALIZATION_FAILED;
  }

  VKAPI_ATTR VkResult VKAPI_CALL vkCreateImage(VkDevice device, const VkImageCreateInfo* info,
      const VkAllocationCallbacks* allocator, VkImage* image) {
    auto fn = deviceFunction<PFN_vkCreateImage>(device, "vkCreateImage");
    return fn ? fn(device, info, allocator, image) : VK_ERROR_INITIALIZATION_FAILED;
  }

  VKAPI_ATTR void VKAPI_CALL vkDestroyBuffer(VkDevice device, VkBuffer buffer, const VkAllocationCallbacks* allocator) {
    if (auto fn = deviceFunction<PFN_vkDestroyBuffer>(device, "vkDestroyBuffer"))
      fn(device, buffer, allocator);
  }

  VKAPI_ATTR void VKAPI_CALL vkDestroyImage(VkDevice device, VkImage image, const VkAllocationCallbacks* allocator) {
    if (auto fn = deviceFunction<PFN_vkDestroyImage>(device, "vkDestroyImage"))
      fn(device, image, allocator);
  }

  VKAPI_ATTR void VKAPI_CALL vkGetBufferMemoryRequirements(VkDevice device, VkBuffer buffer, VkMemoryRequirements* requirements) {
    if (auto fn = deviceFunction<PFN_vkGetBufferMemoryRequirements>(device, "vkGetBufferMemoryRequirements"))
      fn(device, buffer, requirements);
  }

  VKAPI_ATTR void VKAPI_CALL vkGetImageMemoryRequirements(VkDevice device, VkImage image, VkMemoryRequirements* requirements) {
    if (auto fn = deviceFunction<PFN_vkGetImageMemoryRequirements>(device, "vkGetImageMemoryRequirements"))
      fn(device, image, requirements);
  }

}
