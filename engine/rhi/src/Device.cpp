#include "plana/rhi/Device.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include "DeviceInternal.h"
#include "plana/core/Assert.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"
#include "plana/platform/Platform.h"
#include "plana/platform/Process.h"

#if !defined(PLANA_HEADLESS_ONLY)
#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>
#endif

namespace plana::rhi {

namespace {

constexpr const char* ValidationLayerName = "VK_LAYER_KHRONOS_validation";

void SetEnvironmentVar(const char* Name, const std::string& Value) {
#if defined(_WIN32)
    (void)_putenv_s(Name, Value.c_str());
#else
    (void)setenv(Name, Value.c_str(), 1);
#endif
}

void ConfigureValidationLayerSearchPath() {
    std::vector<std::filesystem::path> CandidateDirs;
#if defined(PLANA_VCPKG_VALIDATION_LAYER_DIR)
    CandidateDirs.emplace_back(PLANA_VCPKG_VALIDATION_LAYER_DIR);
#endif
    std::error_code Ec;
    const std::filesystem::path Cwd = std::filesystem::current_path(Ec);
    if (!Ec) {
        CandidateDirs.push_back(Cwd);
        CandidateDirs.push_back(Cwd / "bin");
    }

#if defined(_WIN32)
    constexpr char PathSeparator = ';';
#else
    constexpr char PathSeparator = ':';
#endif

    std::string CurrentLayerPath = platform::ReadEnvironmentVariable("VK_ADD_LAYER_PATH");
    bool Modified = false;

    for (const std::filesystem::path& Directory : CandidateDirs) {
        if (Directory.empty()) {
            continue;
        }
        const std::filesystem::path Manifest = Directory / "VkLayer_khronos_validation.json";
        if (std::filesystem::exists(Manifest, Ec) && !Ec) {
            const std::string DirectoryString = Directory.string();
            if (CurrentLayerPath.find(DirectoryString) == std::string::npos) {
                if (!CurrentLayerPath.empty()) {
                    CurrentLayerPath.push_back(PathSeparator);
                }
                CurrentLayerPath.append(DirectoryString);
                Modified = true;
            }
        }
    }

    if (Modified) {
        SetEnvironmentVar("VK_ADD_LAYER_PATH", CurrentLayerPath);
    }
}

bool HasLayer(const std::vector<VkLayerProperties>& Layers, const char* Name) {
    return std::ranges::any_of(Layers, [Name](const VkLayerProperties& Prop) {
        return std::strcmp(Prop.layerName, Name) == 0;
    });
}

bool HasExtension(const std::vector<VkExtensionProperties>& Extensions, const char* Name) {
    return std::ranges::any_of(Extensions, [Name](const VkExtensionProperties& Prop) {
        return std::strcmp(Prop.extensionName, Name) == 0;
    });
}

bool FindRayQuerySupport(VkPhysicalDevice PhysicalDevice) {
    u32 ExtensionCount = 0;
    vkEnumerateDeviceExtensionProperties(PhysicalDevice, nullptr, &ExtensionCount, nullptr);
    std::vector<VkExtensionProperties> Extensions(ExtensionCount);
    if (ExtensionCount > 0) {
        vkEnumerateDeviceExtensionProperties(PhysicalDevice, nullptr, &ExtensionCount, Extensions.data());
    }
    if (!HasExtension(Extensions, VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME) ||
        !HasExtension(Extensions, VK_KHR_RAY_QUERY_EXTENSION_NAME) ||
        !HasExtension(Extensions, VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME)) {
        return false;
    }
    VkPhysicalDeviceAccelerationStructureFeaturesKHR AccelerationStructure{};
    AccelerationStructure.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR;
    VkPhysicalDeviceRayQueryFeaturesKHR RayQuery{};
    RayQuery.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR;
    RayQuery.pNext = &AccelerationStructure;
    VkPhysicalDeviceFeatures2 Features{};
    Features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    Features.pNext = &RayQuery;
    vkGetPhysicalDeviceFeatures2(PhysicalDevice, &Features);
    return AccelerationStructure.accelerationStructure == VK_TRUE && RayQuery.rayQuery == VK_TRUE &&
        AccelerationStructure.descriptorBindingAccelerationStructureUpdateAfterBind == VK_TRUE;
}

VKAPI_ATTR VkBool32 VKAPI_CALL DebugUtilitiesMessengerCallback(
    VkDebugUtilsMessageSeverityFlagBitsEXT Severity,
    VkDebugUtilsMessageTypeFlagsEXT MessageType,
    const VkDebugUtilsMessengerCallbackDataEXT* CallbackData,
    void* UserData
) {
    if ((MessageType == VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT) &&
        ((Severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) == 0) && CallbackData->pMessageIdName != nullptr &&
        std::strcmp(CallbackData->pMessageIdName, "Loader Message") == 0) {
        return VK_FALSE;
    }
    if (UserData == nullptr || CallbackData == nullptr || CallbackData->pMessage == nullptr) {
        return VK_FALSE;
    }

    auto* State = static_cast<DeviceImplState*>(UserData);
    const std::string Message(CallbackData->pMessage);

    {
        std::scoped_lock Lock(State->ValidationMutex);
        if ((Severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) != 0) {
            ++State->Validation.ErrorCount;
            if (State->Validation.Messages.size() < 64) {
                State->Validation.Messages.push_back("[ERROR] " + Message);
            }
        } else if ((Severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT) != 0) {
            ++State->Validation.WarningCount;
            if (State->Validation.Messages.size() < 64) {
                State->Validation.Messages.push_back("[WARN] " + Message);
            }
        } else {
            ++State->Validation.InfoCount;
        }
    }

    if ((Severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) != 0) {
        PLANA_LOG_ERROR(Rhi, "{}", Message);
    } else if ((Severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT) != 0) {
        PLANA_LOG_WARN(Rhi, "{}", Message);
    }
    return VK_FALSE;
}

}  // namespace

Device::Device()
    : Impl(std::make_unique<ImplState>()) {}

Device::~Device() {
    Shutdown();
}

// NOLINTNEXTLINE(readability-function-size): predates the limit; split it when you next change it.
core::Result<void> Device::Initialize(const DeviceConfig& Config) {
    if (Impl->Initialized) {
        return {};
    }

    Impl->Config = Config;
    Impl->Properties = DeviceProperties{};
    ResetValidationStats();

    if (Config.EnableValidation) {
        ConfigureValidationLayerSearchPath();
    }

    if (volkInitialize() != VK_SUCCESS) {
        return core::Fail(core::ErrorCode::Unsupported, "volkInitialize failed (no Vulkan loader found on system)");
    }

    u32 LayerCount = 0;
    vkEnumerateInstanceLayerProperties(&LayerCount, nullptr);
    std::vector<VkLayerProperties> AvailableLayers(LayerCount);
    if (LayerCount > 0) {
        vkEnumerateInstanceLayerProperties(&LayerCount, AvailableLayers.data());
    }

    u32 ExtensionCount = 0;
    vkEnumerateInstanceExtensionProperties(nullptr, &ExtensionCount, nullptr);
    std::vector<VkExtensionProperties> AvailableExtensions(ExtensionCount);
    if (ExtensionCount > 0) {
        vkEnumerateInstanceExtensionProperties(nullptr, &ExtensionCount, AvailableExtensions.data());
    }

    std::vector<const char*> EnabledLayers;
    std::vector<const char*> EnabledInstanceExtensions;
    bool HasDebugUtilities = HasExtension(AvailableExtensions, VK_EXT_DEBUG_UTILS_EXTENSION_NAME);

    if (Config.EnableValidation && HasLayer(AvailableLayers, ValidationLayerName)) {
        EnabledLayers.push_back(ValidationLayerName);
        Impl->ValidationEnabled = true;

        if (!HasDebugUtilities) {
            u32 ValidationExtensionCount = 0;
            vkEnumerateInstanceExtensionProperties(ValidationLayerName, &ValidationExtensionCount, nullptr);
            std::vector<VkExtensionProperties> ValidationExtensions(ValidationExtensionCount);
            if (ValidationExtensionCount > 0) {
                vkEnumerateInstanceExtensionProperties(
                    ValidationLayerName,
                    &ValidationExtensionCount,
                    ValidationExtensions.data()
                );
            }
            HasDebugUtilities = HasExtension(ValidationExtensions, VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
        }
    } else if (Config.EnableValidation) {
        PLANA_LOG_WARN(Rhi, "VK_LAYER_KHRONOS_validation requested but not found by loader");
    }

    if (Impl->ValidationEnabled && HasDebugUtilities) {
        EnabledInstanceExtensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
    }

    if (Config.EnableSwapchain) {
#if defined(PLANA_HEADLESS_ONLY)
        return core::Fail(
            core::ErrorCode::Unsupported,
            "EnableSwapchain=true is unsupported when PLANA_HEADLESS_ONLY=ON"
        );
#else
        if (Config.TargetPlatform == nullptr || Config.TargetPlatform->GetNativeWindowHandle() == nullptr) {
            return core::Fail(core::ErrorCode::Unsupported, "EnableSwapchain=true requires an initialized SDL3 window");
        }
        Uint32 SdlExtensionCount = 0;
        const char* const* SdlExtensions = SDL_Vulkan_GetInstanceExtensions(&SdlExtensionCount);
        if (SdlExtensions == nullptr || SdlExtensionCount == 0) {
            return core::Fail(
                core::ErrorCode::DeviceLost,
                std::format("SDL_Vulkan_GetInstanceExtensions failed: {}", SDL_GetError())
            );
        }
        for (Uint32 Index = 0; Index < SdlExtensionCount; ++Index) {
            EnabledInstanceExtensions.push_back(SdlExtensions[Index]);
        }
#endif
    }

    VkApplicationInfo AppInfo{};
    AppInfo.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    AppInfo.pApplicationName = Config.ApplicationName.c_str();
    AppInfo.applicationVersion = VK_MAKE_VERSION(0, 1, 0);
    AppInfo.pEngineName = "PlanaEngine";
    AppInfo.engineVersion = VK_MAKE_VERSION(0, 1, 0);
    AppInfo.apiVersion = VK_API_VERSION_1_3;

    VkDebugUtilsMessengerCreateInfoEXT DebugCreateInfo{};
    DebugCreateInfo.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
    DebugCreateInfo.messageSeverity =
        VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
    DebugCreateInfo.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
        VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
    DebugCreateInfo.pfnUserCallback = DebugUtilitiesMessengerCallback;
    DebugCreateInfo.pUserData = Impl.get();

    VkInstanceCreateInfo InstanceInfo{};
    InstanceInfo.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    InstanceInfo.pApplicationInfo = &AppInfo;
    InstanceInfo.enabledLayerCount = static_cast<u32>(EnabledLayers.size());
    InstanceInfo.ppEnabledLayerNames = EnabledLayers.empty() ? nullptr : EnabledLayers.data();
    InstanceInfo.enabledExtensionCount = static_cast<u32>(EnabledInstanceExtensions.size());
    InstanceInfo.ppEnabledExtensionNames =
        EnabledInstanceExtensions.empty() ? nullptr : EnabledInstanceExtensions.data();
    if (Impl->ValidationEnabled && HasDebugUtilities) {
        InstanceInfo.pNext = &DebugCreateInfo;
    }

    if (vkCreateInstance(&InstanceInfo, nullptr, &Impl->Instance) != VK_SUCCESS) {
        return core::Fail(core::ErrorCode::DeviceLost, "vkCreateInstance (Vulkan 1.3) failed");
    }
    volkLoadInstance(Impl->Instance);

    if (Impl->ValidationEnabled && HasDebugUtilities && vkCreateDebugUtilsMessengerEXT != nullptr) {
        (void)vkCreateDebugUtilsMessengerEXT(Impl->Instance, &DebugCreateInfo, nullptr, &Impl->DebugMessenger);
    }

    if (Config.EnableSwapchain) {
#if !defined(PLANA_HEADLESS_ONLY)
        auto* Window = static_cast<SDL_Window*>(Config.TargetPlatform->GetNativeWindowHandle());
        if (!SDL_Vulkan_CreateSurface(Window, Impl->Instance, nullptr, &Impl->Surface)) {
            Shutdown();
            return core::Fail(
                core::ErrorCode::DeviceLost,
                std::format("SDL_Vulkan_CreateSurface failed: {}", SDL_GetError())
            );
        }
#endif
    }

    u32 PhysicalCount = 0;
    vkEnumeratePhysicalDevices(Impl->Instance, &PhysicalCount, nullptr);
    if (PhysicalCount == 0) {
        Shutdown();
        return core::Fail(core::ErrorCode::Unsupported, "No Vulkan physical devices detected");
    }
    std::vector<VkPhysicalDevice> PhysicalDevices(PhysicalCount);
    vkEnumeratePhysicalDevices(Impl->Instance, &PhysicalCount, PhysicalDevices.data());

    i32 BestScore = -1;
    u32 BestQueueFamily = 0;

    for (VkPhysicalDevice Candidate : PhysicalDevices) {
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

        VkPhysicalDeviceProperties Props{};
        vkGetPhysicalDeviceProperties(Candidate, &Props);

        if (Props.apiVersion < VK_API_VERSION_1_3) {
            continue;
        }
        if (Features13.dynamicRendering == VK_FALSE || Features13.synchronization2 == VK_FALSE ||
            Features12.timelineSemaphore == VK_FALSE || Features12.descriptorIndexing == VK_FALSE ||
            Features12.bufferDeviceAddress == VK_FALSE || Features12.scalarBlockLayout == VK_FALSE ||
            Features11.shaderDrawParameters == VK_FALSE || Features2.features.drawIndirectFirstInstance == VK_FALSE) {
            continue;
        }

        if (Config.EnableSwapchain) {
            u32 DeviceExtensionCount = 0;
            vkEnumerateDeviceExtensionProperties(Candidate, nullptr, &DeviceExtensionCount, nullptr);
            std::vector<VkExtensionProperties> DeviceExtensions(DeviceExtensionCount);
            if (DeviceExtensionCount > 0) {
                vkEnumerateDeviceExtensionProperties(
                    Candidate,
                    nullptr,
                    &DeviceExtensionCount,
                    DeviceExtensions.data()
                );
            }
            if (!HasExtension(DeviceExtensions, VK_KHR_SWAPCHAIN_EXTENSION_NAME)) {
                continue;
            }
        }

        u32 QueueFamilyCount = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(Candidate, &QueueFamilyCount, nullptr);
        std::vector<VkQueueFamilyProperties> QueueProps(QueueFamilyCount);
        vkGetPhysicalDeviceQueueFamilyProperties(Candidate, &QueueFamilyCount, QueueProps.data());

        bool FoundQueue = false;
        u32 CandidateQueueFamily = 0;
        for (u32 QIndex = 0; QIndex < QueueFamilyCount; ++QIndex) {
            const VkQueueFlags RequiredFlags = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT;
            if ((QueueProps[QIndex].queueFlags & RequiredFlags) != RequiredFlags) {
                continue;
            }
            if (Config.EnableSwapchain) {
                VkBool32 SupportsPresent = VK_FALSE;
                vkGetPhysicalDeviceSurfaceSupportKHR(Candidate, QIndex, Impl->Surface, &SupportsPresent);
                if (SupportsPresent == VK_FALSE) {
                    continue;
                }
            }
            CandidateQueueFamily = QIndex;
            FoundQueue = true;
            break;
        }

        if (!FoundQueue) {
            continue;
        }

        i32 Score = 100;
        if (Config.PreferSoftwareAdapter && Props.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU) {
            Score += 10000;
        } else if (Props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) {
            Score += 1000;
        } else if (Props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU) {
            Score += 500;
        }

        if (Score > BestScore) {
            BestScore = Score;
            Impl->PhysicalDevice = Candidate;
            BestQueueFamily = CandidateQueueFamily;
        }
    }

    if (Impl->PhysicalDevice == VK_NULL_HANDLE) {
        Shutdown();
        return core::Fail(core::ErrorCode::Unsupported, "No Vulkan 1.3 capable physical device found");
    }

    Impl->GraphicsQueueFamily = BestQueueFamily;

    VkPhysicalDeviceVulkan12Properties Props12{
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES,
        .driverID = VK_DRIVER_ID_NVIDIA_PROPRIETARY,
    };
    VkPhysicalDeviceProperties2 Props2{};
    Props2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    Props2.pNext = &Props12;
    vkGetPhysicalDeviceProperties2(Impl->PhysicalDevice, &Props2);

    const VkPhysicalDeviceProperties& RawProps = Props2.properties;
    Impl->Properties.DeviceName = RawProps.deviceName;
    Impl->Properties.VendorId = RawProps.vendorID;
    Impl->Properties.DeviceId = RawProps.deviceID;
    Impl->Properties.ApiVersionMajor = VK_API_VERSION_MAJOR(RawProps.apiVersion);
    Impl->Properties.ApiVersionMinor = VK_API_VERSION_MINOR(RawProps.apiVersion);
    Impl->Properties.ApiVersionPatch = VK_API_VERSION_PATCH(RawProps.apiVersion);
    Impl->Properties.IsDiscreteGpu = (RawProps.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU);
    Impl->Properties.IsSoftwareRasterizer = (RawProps.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU);
    Impl->Properties.SupportsDynamicRendering = true;
    Impl->Properties.SupportsSynchronization2 = true;
    Impl->Properties.SupportsBindless = true;
    Impl->Properties.SupportsBufferDeviceAddress = true;
    Impl->Properties.TimestampPeriodNs = RawProps.limits.timestampPeriod;
    Impl->Properties.MaxStorageBufferRange = static_cast<u64>(RawProps.limits.maxStorageBufferRange);

    u32 FinalQueueFamilyCount = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(Impl->PhysicalDevice, &FinalQueueFamilyCount, nullptr);
    std::vector<VkQueueFamilyProperties> FinalQueueProps(FinalQueueFamilyCount);
    if (FinalQueueFamilyCount > 0) {
        vkGetPhysicalDeviceQueueFamilyProperties(Impl->PhysicalDevice, &FinalQueueFamilyCount, FinalQueueProps.data());
    }
    Impl->Properties.SupportsTimestampQueries = (Impl->GraphicsQueueFamily < FinalQueueProps.size()) &&
        (FinalQueueProps[Impl->GraphicsQueueFamily].timestampValidBits > 0) && (RawProps.limits.timestampPeriod > 0.0f);

    const f32 QueuePriority = 1.0f;
    VkDeviceQueueCreateInfo QueueInfo{};
    QueueInfo.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    QueueInfo.queueFamilyIndex = Impl->GraphicsQueueFamily;
    QueueInfo.queueCount = 1;
    QueueInfo.pQueuePriorities = &QueuePriority;

    VkPhysicalDeviceVulkan13Features Supported13{};
    Supported13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
    VkPhysicalDeviceVulkan12Features Supported12{};
    Supported12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
    Supported12.pNext = &Supported13;
    VkPhysicalDeviceVulkan11Features Supported11{};
    Supported11.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES;
    Supported11.pNext = &Supported12;
    VkPhysicalDeviceFeatures2 Supported2{};
    Supported2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    Supported2.pNext = &Supported11;
    vkGetPhysicalDeviceFeatures2(Impl->PhysicalDevice, &Supported2);
    const VkPhysicalDeviceFeatures& Supported10 = Supported2.features;

    VkPhysicalDeviceVulkan13Features Enable13{};
    Enable13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
    Enable13.dynamicRendering = VK_TRUE;
    Enable13.synchronization2 = VK_TRUE;

    VkPhysicalDeviceVulkan12Features Enable12{};
    Enable12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
    Enable12.pNext = &Enable13;
    Enable12.descriptorIndexing = VK_TRUE;
    Enable12.shaderSampledImageArrayNonUniformIndexing = VK_TRUE;
    Enable12.shaderStorageBufferArrayNonUniformIndexing = VK_TRUE;
    Enable12.descriptorBindingSampledImageUpdateAfterBind = VK_TRUE;
    Enable12.descriptorBindingStorageBufferUpdateAfterBind = VK_TRUE;
    Enable12.descriptorBindingPartiallyBound = VK_TRUE;
    Enable12.runtimeDescriptorArray = VK_TRUE;
    Enable12.timelineSemaphore = VK_TRUE;
    Enable12.bufferDeviceAddress = VK_TRUE;
    Enable12.scalarBlockLayout = VK_TRUE;
    if (Supported12.drawIndirectCount == VK_TRUE) {
        Enable12.drawIndirectCount = VK_TRUE;
        Impl->Properties.SupportsDrawIndirectCount = true;
    }

    VkPhysicalDeviceVulkan11Features Enable11{};
    Enable11.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES;
    Enable11.pNext = &Enable12;
    if (Supported11.shaderDrawParameters == VK_TRUE) {
        Enable11.shaderDrawParameters = VK_TRUE;
    }

    VkPhysicalDeviceFeatures Enable10{};
    if (Supported10.fillModeNonSolid == VK_TRUE) {
        Enable10.fillModeNonSolid = VK_TRUE;
        Impl->Properties.SupportsWireframe = true;
    }
    if (Supported10.multiDrawIndirect == VK_TRUE) {
        Enable10.multiDrawIndirect = VK_TRUE;
        Impl->Properties.SupportsMultiDrawIndirect = true;
    }
    if (Supported10.drawIndirectFirstInstance == VK_TRUE) {
        Enable10.drawIndirectFirstInstance = VK_TRUE;
    }
    if (Supported10.samplerAnisotropy == VK_TRUE) {
        Enable10.samplerAnisotropy = VK_TRUE;
        Impl->Properties.SupportsSamplerAnisotropy = true;
        Impl->Properties.MaxSamplerAnisotropy = RawProps.limits.maxSamplerAnisotropy;
    }
    if (Supported10.depthClamp == VK_TRUE) {
        Enable10.depthClamp = VK_TRUE;
        Impl->Properties.SupportsDepthClamp = true;
    }
    if (Supported10.imageCubeArray == VK_TRUE) {
        Enable10.imageCubeArray = VK_TRUE;
    }
    if (Supported10.textureCompressionBC == VK_TRUE) {
        Enable10.textureCompressionBC = VK_TRUE;
    } else {
        PLANA_LOG_WARN(Rhi, "The GPU has no BC texture compression: cooked textures draw as the fallback texture");
    }

    std::vector<const char*> EnabledDeviceExtensions;
    if (Config.EnableSwapchain) {
        EnabledDeviceExtensions.push_back(VK_KHR_SWAPCHAIN_EXTENSION_NAME);
    }

    VkPhysicalDeviceAccelerationStructureFeaturesKHR EnableAccelerationStructure{};
    EnableAccelerationStructure.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR;
    VkPhysicalDeviceRayQueryFeaturesKHR EnableRayQuery{};
    EnableRayQuery.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR;
    void* DeviceFeatureChain = &Enable11;
    if (FindRayQuerySupport(Impl->PhysicalDevice)) {
        EnabledDeviceExtensions.push_back(VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME);
        EnabledDeviceExtensions.push_back(VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME);
        EnabledDeviceExtensions.push_back(VK_KHR_RAY_QUERY_EXTENSION_NAME);
        EnableAccelerationStructure.accelerationStructure = VK_TRUE;
        EnableAccelerationStructure.descriptorBindingAccelerationStructureUpdateAfterBind = VK_TRUE;
        EnableAccelerationStructure.pNext = &Enable11;
        EnableRayQuery.rayQuery = VK_TRUE;
        EnableRayQuery.pNext = &EnableAccelerationStructure;
        DeviceFeatureChain = &EnableRayQuery;
        Impl->Properties.SupportsRayQuery = true;

        VkPhysicalDeviceAccelerationStructurePropertiesKHR AccelerationStructureProperties{};
        AccelerationStructureProperties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR;
        VkPhysicalDeviceProperties2 RayProperties2{};
        RayProperties2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
        RayProperties2.pNext = &AccelerationStructureProperties;
        vkGetPhysicalDeviceProperties2(Impl->PhysicalDevice, &RayProperties2);
        Impl->ScratchAlignmentBytes =
            std::max<u32>(AccelerationStructureProperties.minAccelerationStructureScratchOffsetAlignment, 1u);
    }

    VkDeviceCreateInfo DeviceInfo{};
    DeviceInfo.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    DeviceInfo.pNext = DeviceFeatureChain;
    DeviceInfo.queueCreateInfoCount = 1;
    DeviceInfo.pQueueCreateInfos = &QueueInfo;
    DeviceInfo.pEnabledFeatures = &Enable10;
    DeviceInfo.enabledExtensionCount = static_cast<u32>(EnabledDeviceExtensions.size());
    DeviceInfo.ppEnabledExtensionNames = EnabledDeviceExtensions.empty() ? nullptr : EnabledDeviceExtensions.data();

    if (vkCreateDevice(Impl->PhysicalDevice, &DeviceInfo, nullptr, &Impl->LogicalDevice) != VK_SUCCESS) {
        Shutdown();
        return core::Fail(core::ErrorCode::DeviceLost, "vkCreateDevice failed");
    }
    volkLoadDevice(Impl->LogicalDevice);
    vkGetDeviceQueue(Impl->LogicalDevice, Impl->GraphicsQueueFamily, 0, &Impl->GraphicsQueue);

    VmaVulkanFunctions VmaFunctions{};
    VmaFunctions.vkGetInstanceProcAddr = vkGetInstanceProcAddr;
    VmaFunctions.vkGetDeviceProcAddr = vkGetDeviceProcAddr;

    VmaAllocatorCreateInfo AllocationInfo{};
    AllocationInfo.flags = VMA_ALLOCATOR_CREATE_BUFFER_DEVICE_ADDRESS_BIT;
    AllocationInfo.vulkanApiVersion = VK_API_VERSION_1_3;
    AllocationInfo.physicalDevice = Impl->PhysicalDevice;
    AllocationInfo.device = Impl->LogicalDevice;
    AllocationInfo.instance = Impl->Instance;
    AllocationInfo.pVulkanFunctions = &VmaFunctions;

    if (vmaCreateAllocator(&AllocationInfo, &Impl->Allocator) != VK_SUCCESS) {
        Shutdown();
        return core::Fail(core::ErrorCode::DeviceLost, "vmaCreateAllocator failed");
    }

    VkCommandPoolCreateInfo PoolInfo{};
    PoolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    PoolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    PoolInfo.queueFamilyIndex = Impl->GraphicsQueueFamily;

    if (vkCreateCommandPool(Impl->LogicalDevice, &PoolInfo, nullptr, &Impl->ImmediatePool) != VK_SUCCESS) {
        Shutdown();
        return core::Fail(core::ErrorCode::DeviceLost, "vkCreateCommandPool failed");
    }

    VkCommandBufferAllocateInfo CommandAllocateInfo{};
    CommandAllocateInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    CommandAllocateInfo.commandPool = Impl->ImmediatePool;
    CommandAllocateInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    CommandAllocateInfo.commandBufferCount = 1;
    if (vkAllocateCommandBuffers(Impl->LogicalDevice, &CommandAllocateInfo, &Impl->ImmediateCommand) != VK_SUCCESS) {
        Shutdown();
        return core::Fail(core::ErrorCode::DeviceLost, "vkAllocateCommandBuffers failed");
    }

    VkFenceCreateInfo ImmediateFenceInfo{};
    ImmediateFenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    if (vkCreateFence(Impl->LogicalDevice, &ImmediateFenceInfo, nullptr, &Impl->ImmediateFence) != VK_SUCCESS) {
        Shutdown();
        return core::Fail(core::ErrorCode::DeviceLost, "vkCreateFence failed");
    }

    VkSemaphoreTypeCreateInfo TimelineType{};
    TimelineType.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO;
    TimelineType.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    TimelineType.initialValue = 0;

    VkSemaphoreCreateInfo TimelineInfo{};
    TimelineInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    TimelineInfo.pNext = &TimelineType;
    if (vkCreateSemaphore(Impl->LogicalDevice, &TimelineInfo, nullptr, &Impl->TimelineSemaphore) != VK_SUCCESS) {
        Shutdown();
        return core::Fail(core::ErrorCode::DeviceLost, "vkCreateSemaphore failed");
    }

    for (FrameSyncSlot& Frame : Impl->Frames) {
        if (vkCreateCommandPool(Impl->LogicalDevice, &PoolInfo, nullptr, &Frame.CommandPool) != VK_SUCCESS) {
            Shutdown();
            return core::Fail(core::ErrorCode::DeviceLost, "vkCreateCommandPool failed");
        }
        VkCommandBufferAllocateInfo FrameCommandAllocateInfo = CommandAllocateInfo;
        FrameCommandAllocateInfo.commandPool = Frame.CommandPool;
        if (vkAllocateCommandBuffers(Impl->LogicalDevice, &FrameCommandAllocateInfo, &Frame.CommandBuffer) !=
            VK_SUCCESS) {
            Shutdown();
            return core::Fail(core::ErrorCode::DeviceLost, "vkAllocateCommandBuffers failed");
        }

        VkFenceCreateInfo SignaledFenceInfo{};
        SignaledFenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        SignaledFenceInfo.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        if (vkCreateFence(Impl->LogicalDevice, &SignaledFenceInfo, nullptr, &Frame.InFlightFence) != VK_SUCCESS) {
            Shutdown();
            return core::Fail(core::ErrorCode::DeviceLost, "vkCreateFence failed");
        }

        VkSemaphoreCreateInfo BinarySemaphoreInfo{};
        BinarySemaphoreInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
        if (vkCreateSemaphore(Impl->LogicalDevice, &BinarySemaphoreInfo, nullptr, &Frame.ImageAvailableSemaphore) !=
            VK_SUCCESS) {
            Shutdown();
            return core::Fail(core::ErrorCode::DeviceLost, "vkCreateSemaphore failed");
        }

        if (Impl->Properties.SupportsTimestampQueries) {
            VkQueryPoolCreateInfo QueryInfo{};
            QueryInfo.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
            QueryInfo.queryType = VK_QUERY_TYPE_TIMESTAMP;
            QueryInfo.queryCount = FrameSyncSlot::MaxTimestampQueries;
            if (vkCreateQueryPool(Impl->LogicalDevice, &QueryInfo, nullptr, &Frame.TimestampPool) != VK_SUCCESS) {
                Frame.TimestampPool = VK_NULL_HANDLE;
                Impl->Properties.SupportsTimestampQueries = false;
            }
        }
    }

    const u32 TotalSafeSamplers = std::max<u32>(64u, Props12.maxPerStageDescriptorUpdateAfterBindSamplers / 2u);
    const u32 MaxSafeBuffers = std::max<u32>(64u, Props12.maxPerStageDescriptorUpdateAfterBindStorageBuffers / 2u);

    Impl->MaxBindlessTextures = std::min<u32>(4096u, (TotalSafeSamplers * 3u) / 4u);
    const u32 RemainingSamplers = std::max<u32>(16u, TotalSafeSamplers - Impl->MaxBindlessTextures);
    Impl->MaxBindlessCubemaps = std::min<u32>(256u, std::max<u32>(8u, RemainingSamplers / 2u));
    Impl->MaxBindlessShadowArrays = std::min<u32>(128u, std::max<u32>(4u, RemainingSamplers / 4u));
    Impl->MaxBindlessBuffers = std::min<u32>(2048u, MaxSafeBuffers);

    const VkShaderStageFlags AllBindlessStages = VK_SHADER_STAGE_ALL_GRAPHICS | VK_SHADER_STAGE_COMPUTE_BIT;

    std::array<VkDescriptorSetLayoutBinding, 5> BindlessBindings{};
    BindlessBindings[0] = {
        .binding = 0,
        .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
        .descriptorCount = Impl->MaxBindlessTextures,
        .stageFlags = AllBindlessStages,
    };
    BindlessBindings[1] = {
        .binding = 1,
        .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
        .descriptorCount = Impl->MaxBindlessBuffers,
        .stageFlags = AllBindlessStages,
    };
    BindlessBindings[2] = {
        .binding = 2,
        .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
        .descriptorCount = Impl->MaxBindlessCubemaps,
        .stageFlags = AllBindlessStages,
    };
    BindlessBindings[3] = {
        .binding = 3,
        .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
        .descriptorCount = Impl->MaxBindlessShadowArrays,
        .stageFlags = AllBindlessStages,
    };

    BindlessBindings[4] = {
        .binding = 4,
        .descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR,
        .descriptorCount = 1,
        .stageFlags = AllBindlessStages,
    };
    const u32 BindlessBindingCount = Impl->Properties.SupportsRayQuery ? 5u : 4u;

    const VkDescriptorBindingFlags BindlessFlags =
        VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT;
    const std::array<VkDescriptorBindingFlags, 5> BindingFlagsArray = {
        BindlessFlags,
        BindlessFlags,
        BindlessFlags,
        BindlessFlags,
        BindlessFlags,
    };

    VkDescriptorSetLayoutBindingFlagsCreateInfo BindingFlagsInfo{};
    BindingFlagsInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO;
    BindingFlagsInfo.bindingCount = BindlessBindingCount;
    BindingFlagsInfo.pBindingFlags = BindingFlagsArray.data();

    VkDescriptorSetLayoutCreateInfo SetLayoutInfo{};
    SetLayoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    SetLayoutInfo.pNext = &BindingFlagsInfo;
    SetLayoutInfo.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT;
    SetLayoutInfo.bindingCount = BindlessBindingCount;
    SetLayoutInfo.pBindings = BindlessBindings.data();

    if (vkCreateDescriptorSetLayout(Impl->LogicalDevice, &SetLayoutInfo, nullptr, &Impl->BindlessLayout) !=
        VK_SUCCESS) {
        Shutdown();
        return core::Fail(core::ErrorCode::DeviceLost, "vkCreateDescriptorSetLayout failed");
    }

    const u32 CombinedSamplerPoolTotal =
        Impl->MaxBindlessTextures + Impl->MaxBindlessCubemaps + Impl->MaxBindlessShadowArrays;

    const std::array<VkDescriptorPoolSize, 3> PoolSizes = {
        VkDescriptorPoolSize{
            .type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
            .descriptorCount = CombinedSamplerPoolTotal,
        },
        VkDescriptorPoolSize{
            .type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
            .descriptorCount = Impl->MaxBindlessBuffers,
        },
        VkDescriptorPoolSize{
            .type = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR,
            .descriptorCount = 1,
        },
    };

    VkDescriptorPoolCreateInfo DescriptorPoolInfo{};
    DescriptorPoolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    DescriptorPoolInfo.flags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT;
    DescriptorPoolInfo.maxSets = 1;
    DescriptorPoolInfo.poolSizeCount = Impl->Properties.SupportsRayQuery ? 3u : 2u;
    DescriptorPoolInfo.pPoolSizes = PoolSizes.data();

    if (vkCreateDescriptorPool(Impl->LogicalDevice, &DescriptorPoolInfo, nullptr, &Impl->BindlessPool) != VK_SUCCESS) {
        Shutdown();
        return core::Fail(core::ErrorCode::DeviceLost, "vkCreateDescriptorPool failed");
    }

    VkDescriptorSetAllocateInfo DescriptorAllocator{};
    DescriptorAllocator.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    DescriptorAllocator.descriptorPool = Impl->BindlessPool;
    DescriptorAllocator.descriptorSetCount = 1;
    DescriptorAllocator.pSetLayouts = &Impl->BindlessLayout;

    if (vkAllocateDescriptorSets(Impl->LogicalDevice, &DescriptorAllocator, &Impl->BindlessSet) != VK_SUCCESS) {
        Shutdown();
        return core::Fail(core::ErrorCode::DeviceLost, "vkAllocateDescriptorSets failed");
    }

    if (Config.EnableSwapchain) {
        const u32 InitialWidth = Config.TargetPlatform->GetWindowWidth();
        const u32 InitialHeight = Config.TargetPlatform->GetWindowHeight();
        if (!CreateOrRecreateSwapchain(*Impl, InitialWidth, InitialHeight)) {
            Shutdown();
            return core::Fail(core::ErrorCode::DeviceLost, "CreateOrRecreateSwapchain failed");
        }
    }

    Impl->Initialized = true;
    PLANA_LOG_INFO(
        Rhi,
        "Initialized Vulkan {}.{}.{} on '{}' (validation={}, swapchain={})",
        Impl->Properties.ApiVersionMajor,
        Impl->Properties.ApiVersionMinor,
        Impl->Properties.ApiVersionPatch,
        Impl->Properties.DeviceName,
        Impl->ValidationEnabled,
        Impl->Swapchain != VK_NULL_HANDLE
    );
    return {};
}

void Device::Shutdown() {
    if (!Impl) {
        return;
    }

    if (Impl->LogicalDevice != VK_NULL_HANDLE) {
        (void)vkDeviceWaitIdle(Impl->LogicalDevice);
        (void)FlushDeferredGarbage(*Impl, UINT64_MAX, true);
    }

    for (AccelerationStructureSlot& Slot : Impl->AccelerationStructures) {
        if (Slot.Alive && Slot.Structure != VK_NULL_HANDLE) {
            vkDestroyAccelerationStructureKHR(Impl->LogicalDevice, Slot.Structure, nullptr);
        }
        Slot.Alive = false;
    }
    Impl->AccelerationStructures.clear();
    Impl->FreeAccelerationStructureIndices.clear();

    for (ComputePipelineSlot& Slot : Impl->ComputePipelines) {
        if (Slot.Alive) {
            if (Slot.Pipeline != VK_NULL_HANDLE) {
                vkDestroyPipeline(Impl->LogicalDevice, Slot.Pipeline, nullptr);
            }
            if (Slot.Layout != VK_NULL_HANDLE) {
                vkDestroyPipelineLayout(Impl->LogicalDevice, Slot.Layout, nullptr);
            }
            Slot.Alive = false;
        }
    }
    Impl->ComputePipelines.clear();
    Impl->FreeComputePipelineIndices.clear();

    for (PipelineSlot& Slot : Impl->Pipelines) {
        if (Slot.Alive) {
            if (Slot.Pipeline != VK_NULL_HANDLE) {
                vkDestroyPipeline(Impl->LogicalDevice, Slot.Pipeline, nullptr);
            }
            if (Slot.Layout != VK_NULL_HANDLE) {
                vkDestroyPipelineLayout(Impl->LogicalDevice, Slot.Layout, nullptr);
            }
            Slot.Alive = false;
        }
    }
    Impl->Pipelines.clear();
    Impl->FreePipelineIndices.clear();

    for (ShaderSlot& Slot : Impl->Shaders) {
        if (Slot.Alive && Slot.Module != VK_NULL_HANDLE) {
            vkDestroyShaderModule(Impl->LogicalDevice, Slot.Module, nullptr);
            Slot.Alive = false;
        }
    }
    Impl->Shaders.clear();
    Impl->FreeShaderIndices.clear();

    for (SamplerSlot& Slot : Impl->Samplers) {
        if (Slot.Alive && Slot.Sampler != VK_NULL_HANDLE) {
            vkDestroySampler(Impl->LogicalDevice, Slot.Sampler, nullptr);
            Slot.Alive = false;
        }
    }
    Impl->Samplers.clear();
    Impl->FreeSamplerIndices.clear();

    for (TextureSlot& Slot : Impl->Textures) {
        if (Slot.Alive) {
            for (SubresourceImageView& Sub : Slot.SubViews) {
                if (Sub.View != VK_NULL_HANDLE) {
                    vkDestroyImageView(Impl->LogicalDevice, Sub.View, nullptr);
                }
            }
            Slot.SubViews.clear();
            if (Slot.DepthOnlySampleView != VK_NULL_HANDLE) {
                vkDestroyImageView(Impl->LogicalDevice, Slot.DepthOnlySampleView, nullptr);
                Slot.DepthOnlySampleView = VK_NULL_HANDLE;
            }
            if (Slot.View != VK_NULL_HANDLE) {
                vkDestroyImageView(Impl->LogicalDevice, Slot.View, nullptr);
            }
            if (Slot.Image != VK_NULL_HANDLE && Impl->Allocator != VK_NULL_HANDLE) {
                vmaDestroyImage(Impl->Allocator, Slot.Image, Slot.Allocation);
            }
            Slot.Alive = false;
        }
    }
    Impl->Textures.clear();
    Impl->FreeTextureIndices.clear();

    for (BufferSlot& Slot : Impl->Buffers) {
        if (Slot.Alive && Slot.Buffer != VK_NULL_HANDLE && Impl->Allocator != VK_NULL_HANDLE) {
            vmaDestroyBuffer(Impl->Allocator, Slot.Buffer, Slot.Allocation);
            Slot.Alive = false;
        }
    }
    Impl->Buffers.clear();
    Impl->FreeBufferIndices.clear();

    DestroySwapchainResources(*Impl);

    if (Impl->LogicalDevice != VK_NULL_HANDLE) {
        if (Impl->BindlessPool != VK_NULL_HANDLE) {
            vkDestroyDescriptorPool(Impl->LogicalDevice, Impl->BindlessPool, nullptr);
            Impl->BindlessPool = VK_NULL_HANDLE;
            Impl->BindlessSet = VK_NULL_HANDLE;
        }
        if (Impl->BindlessLayout != VK_NULL_HANDLE) {
            vkDestroyDescriptorSetLayout(Impl->LogicalDevice, Impl->BindlessLayout, nullptr);
            Impl->BindlessLayout = VK_NULL_HANDLE;
        }

        for (FrameSyncSlot& Frame : Impl->Frames) {
            if (Frame.TimestampPool != VK_NULL_HANDLE) {
                vkDestroyQueryPool(Impl->LogicalDevice, Frame.TimestampPool, nullptr);
                Frame.TimestampPool = VK_NULL_HANDLE;
            }
            if (Frame.ImageAvailableSemaphore != VK_NULL_HANDLE) {
                vkDestroySemaphore(Impl->LogicalDevice, Frame.ImageAvailableSemaphore, nullptr);
                Frame.ImageAvailableSemaphore = VK_NULL_HANDLE;
            }
            if (Frame.InFlightFence != VK_NULL_HANDLE) {
                vkDestroyFence(Impl->LogicalDevice, Frame.InFlightFence, nullptr);
                Frame.InFlightFence = VK_NULL_HANDLE;
            }
            if (Frame.CommandPool != VK_NULL_HANDLE) {
                vkDestroyCommandPool(Impl->LogicalDevice, Frame.CommandPool, nullptr);
                Frame.CommandPool = VK_NULL_HANDLE;
                Frame.CommandBuffer = VK_NULL_HANDLE;
            }
        }

        if (Impl->TimelineSemaphore != VK_NULL_HANDLE) {
            vkDestroySemaphore(Impl->LogicalDevice, Impl->TimelineSemaphore, nullptr);
            Impl->TimelineSemaphore = VK_NULL_HANDLE;
        }
        if (Impl->ImmediateFence != VK_NULL_HANDLE) {
            vkDestroyFence(Impl->LogicalDevice, Impl->ImmediateFence, nullptr);
            Impl->ImmediateFence = VK_NULL_HANDLE;
        }
        if (Impl->ImmediatePool != VK_NULL_HANDLE) {
            vkDestroyCommandPool(Impl->LogicalDevice, Impl->ImmediatePool, nullptr);
            Impl->ImmediatePool = VK_NULL_HANDLE;
            Impl->ImmediateCommand = VK_NULL_HANDLE;
        }
    }

    if (Impl->Allocator != VK_NULL_HANDLE) {
        vmaDestroyAllocator(Impl->Allocator);
        Impl->Allocator = VK_NULL_HANDLE;
    }

    if (Impl->LogicalDevice != VK_NULL_HANDLE) {
        vkDestroyDevice(Impl->LogicalDevice, nullptr);
        Impl->LogicalDevice = VK_NULL_HANDLE;
    }

    if (Impl->Surface != VK_NULL_HANDLE && Impl->Instance != VK_NULL_HANDLE) {
        vkDestroySurfaceKHR(Impl->Instance, Impl->Surface, nullptr);
        Impl->Surface = VK_NULL_HANDLE;
    }

    if (Impl->DebugMessenger != VK_NULL_HANDLE && Impl->Instance != VK_NULL_HANDLE &&
        vkDestroyDebugUtilsMessengerEXT != nullptr) {
        vkDestroyDebugUtilsMessengerEXT(Impl->Instance, Impl->DebugMessenger, nullptr);
        Impl->DebugMessenger = VK_NULL_HANDLE;
    }

    if (Impl->Instance != VK_NULL_HANDLE) {
        vkDestroyInstance(Impl->Instance, nullptr);
        Impl->Instance = VK_NULL_HANDLE;
    }

    Impl->PhysicalDevice = VK_NULL_HANDLE;
    Impl->GraphicsQueue = VK_NULL_HANDLE;
    Impl->NextBindlessTextureSlot = 0;
    Impl->FreeBindlessTextureSlots.clear();
    Impl->BindlessTextureAlive.clear();
    Impl->NextBindlessBufferSlot = 0;
    Impl->FreeBindlessBufferSlots.clear();
    Impl->BindlessBufferAlive.clear();
    Impl->NextBindlessCubemapSlot = 0;
    Impl->FreeBindlessCubemapSlots.clear();
    Impl->BindlessCubemapAlive.clear();
    Impl->NextBindlessShadowArraySlot = 0;
    Impl->FreeBindlessShadowArraySlots.clear();
    Impl->BindlessShadowArrayAlive.clear();
    Impl->PendingDeletions.clear();
    Impl->PendingBindlessFrees.clear();
    Impl->NextTimelineValue = 0;
    Impl->CurrentFrameSlot = 0;
    Impl->FrameActive = false;
    Impl->DeviceLost = false;
    Impl->ValidationEnabled = false;
    Impl->Initialized = false;
}

bool Device::IsInitialized() const noexcept {
    return Impl && Impl->Initialized;
}

bool Device::IsValidationEnabled() const noexcept {
    return Impl && Impl->ValidationEnabled;
}

const DeviceProperties& Device::GetProperties() const noexcept {
    return Impl->Properties;
}

ValidationStats Device::GetValidationStats() const {
    std::scoped_lock Lock(Impl->ValidationMutex);
    return Impl->Validation;
}

void Device::ResetValidationStats() {
    std::scoped_lock Lock(Impl->ValidationMutex);
    Impl->Validation = ValidationStats{};
}

core::Json Device::Inspect() const {
    const ValidationStats Value = GetValidationStats();
    core::Json PassTimingsJson = core::Json::MakeArray();
    for (const GpuPassTiming& Timing : Impl->LastGpuPassTimings) {
        PassTimingsJson.PushBack({
            {"pass", Timing.Name},
            {"duration_ms", Timing.DurationMs},
        });
    }

    return core::Json{
        {"subsystem", "plana::rhi::Device"},
        {"initialized", Impl->Initialized},
        {"validation_enabled", Impl->ValidationEnabled},
        {"has_swapchain", Impl->Swapchain != VK_NULL_HANDLE},
        {"swapchain_width", Impl->SwapchainWidth},
        {"swapchain_height", Impl->SwapchainHeight},
        {"swapchain_format", core::EnumName(Impl->SwapchainRhiFormat)},
        {"completed_timeline_value", GetCompletedTimelineValue()},
        {"last_gpu_frame_time_ms", Impl->LastGpuFrameTimeMs},
        {"last_gpu_pass_timings", std::move(PassTimingsJson)},
        {"bindless_registered_textures", Impl->NextBindlessTextureSlot},
        {"bindless_free_texture_slots", Impl->FreeBindlessTextureSlots.size()},
        {"bindless_registered_buffers", Impl->NextBindlessBufferSlot},
        {"bindless_free_buffer_slots", Impl->FreeBindlessBufferSlots.size()},
        {"bindless_registered_cubemaps", Impl->NextBindlessCubemapSlot},
        {"bindless_registered_shadow_arrays", Impl->NextBindlessShadowArraySlot},
        {"pending_deferred_deletions", GetPendingDeletionCount()},
        {"total_garbage_collected", Impl->TotalGarbageCollected},
        {"device",
         {
             {"name", Impl->Properties.DeviceName},
             {"vendor_id", Impl->Properties.VendorId},
             {"device_id", Impl->Properties.DeviceId},
             {"api_version",
              std::to_string(Impl->Properties.ApiVersionMajor) + "." +
                  std::to_string(Impl->Properties.ApiVersionMinor) + "." +
                  std::to_string(Impl->Properties.ApiVersionPatch)},
             {"discrete_gpu", Impl->Properties.IsDiscreteGpu},
             {"software_rasterizer", Impl->Properties.IsSoftwareRasterizer},
             {"dynamic_rendering", Impl->Properties.SupportsDynamicRendering},
             {"synchronization2", Impl->Properties.SupportsSynchronization2},
             {"bindless", Impl->Properties.SupportsBindless},
             {"buffer_device_address", Impl->Properties.SupportsBufferDeviceAddress},
             {"draw_indirect_count", Impl->Properties.SupportsDrawIndirectCount},
             {"multi_draw_indirect", Impl->Properties.SupportsMultiDrawIndirect},
             {"sampler_anisotropy", Impl->Properties.SupportsSamplerAnisotropy},
             {"depth_clamp", Impl->Properties.SupportsDepthClamp},
             {"wireframe", Impl->Properties.SupportsWireframe},
             {"timestamp_queries", Impl->Properties.SupportsTimestampQueries},
             {"timestamp_period_nanos", Impl->Properties.TimestampPeriodNs},
         }},
        {"validation",
         {
             {"error_count", Value.ErrorCount},
             {"warning_count", Value.WarningCount},
             {"info_count", Value.InfoCount},
         }},
    };
}

}  // namespace plana::rhi
