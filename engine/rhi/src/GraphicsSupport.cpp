#include "plana/rhi/GraphicsSupport.h"

#include <algorithm>
#include <cstring>
#include <vector>

#include "DeviceInternal.h"

namespace plana::rhi {

bool HasExtension(const std::vector<VkExtensionProperties>& Extensions, const char* Name) {
    return std::ranges::any_of(Extensions, [Name](const VkExtensionProperties& Prop) {
        return std::strcmp(Prop.extensionName, Name) == 0;
    });
}

std::vector<VkExtensionProperties> EnumerateDeviceExtensions(VkPhysicalDevice PhysicalDevice) {
    u32 DeviceExtensionCount = 0;
    vkEnumerateDeviceExtensionProperties(PhysicalDevice, nullptr, &DeviceExtensionCount, nullptr);
    std::vector<VkExtensionProperties> DeviceExtensions(DeviceExtensionCount);
    if (DeviceExtensionCount > 0) {
        vkEnumerateDeviceExtensionProperties(PhysicalDevice, nullptr, &DeviceExtensionCount, DeviceExtensions.data());
    }
    return DeviceExtensions;
}

bool MeetsRequirements(VkPhysicalDevice Candidate, bool NeedsSwapchain) {
    VkPhysicalDeviceProperties Properties{};
    vkGetPhysicalDeviceProperties(Candidate, &Properties);
    if (Properties.apiVersion < VK_API_VERSION_1_3) {
        return false;
    }
    if (NeedsSwapchain && !HasExtension(EnumerateDeviceExtensions(Candidate), VK_KHR_SWAPCHAIN_EXTENSION_NAME)) {
        return false;
    }
    VkPhysicalDeviceVulkan13Features Features13{};
    Features13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
    VkPhysicalDeviceVulkan12Features Features12{};
    Features12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
    Features12.pNext = &Features13;
    VkPhysicalDeviceVulkan11Features Features11{};
    Features11.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES;
    Features11.pNext = &Features12;
    VkPhysicalDeviceFeatures2 Features2{};
    Features2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    Features2.pNext = &Features11;
    vkGetPhysicalDeviceFeatures2(Candidate, &Features2);

    return Features13.dynamicRendering == VK_TRUE && Features13.synchronization2 == VK_TRUE &&
        Features12.timelineSemaphore == VK_TRUE && Features12.descriptorIndexing == VK_TRUE &&
        Features12.bufferDeviceAddress == VK_TRUE && Features12.scalarBlockLayout == VK_TRUE &&
        Features11.shaderDrawParameters == VK_TRUE && Features2.features.drawIndirectFirstInstance == VK_TRUE;
}

bool CanRunEngine() {
    if (volkInitialize() != VK_SUCCESS) {
        return false;
    }
    const VkApplicationInfo Application{
        .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .apiVersion = VK_API_VERSION_1_3,
    };
    const VkInstanceCreateInfo Description{
        .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
        .pApplicationInfo = &Application,
    };
    VkInstance Instance = VK_NULL_HANDLE;
    if (vkCreateInstance(&Description, nullptr, &Instance) != VK_SUCCESS) {
        return false;
    }
    volkLoadInstance(Instance);
    u32 Count = 0;
    vkEnumeratePhysicalDevices(Instance, &Count, nullptr);
    std::vector<VkPhysicalDevice> Candidates(Count);
    vkEnumeratePhysicalDevices(Instance, &Count, Candidates.data());
    const bool HasUsableDevice = std::ranges::any_of(Candidates, [](VkPhysicalDevice Candidate) {
        return MeetsRequirements(Candidate, true);
    });
    vkDestroyInstance(Instance, nullptr);
    return HasUsableDevice;
}

}  // namespace plana::rhi
