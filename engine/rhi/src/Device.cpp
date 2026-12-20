#include "plana/rhi/Device.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <optional>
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
        PLANA_LOG_ERROR("{}", Message);
    } else if ((Severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT) != 0) {
        PLANA_LOG_WARN("{}", Message);
    }
    return VK_FALSE;
}

}  // namespace

namespace {

[[nodiscard]] std::vector<VkLayerProperties> EnumerateInstanceLayers() {
    u32 LayerCount = 0;
    vkEnumerateInstanceLayerProperties(&LayerCount, nullptr);
    std::vector<VkLayerProperties> AvailableLayers(LayerCount);
    if (LayerCount > 0) {
        vkEnumerateInstanceLayerProperties(&LayerCount, AvailableLayers.data());
    }
    return AvailableLayers;
}

// The instance extensions of the loader (LayerName null) or of one layer.
[[nodiscard]] std::vector<VkExtensionProperties> EnumerateInstanceExtensions(const char* LayerName) {
    u32 ExtensionCount = 0;
    vkEnumerateInstanceExtensionProperties(LayerName, &ExtensionCount, nullptr);
    std::vector<VkExtensionProperties> AvailableExtensions(ExtensionCount);
    if (ExtensionCount > 0) {
        vkEnumerateInstanceExtensionProperties(LayerName, &ExtensionCount, AvailableExtensions.data());
    }
    return AvailableExtensions;
}

[[nodiscard]] std::vector<VkExtensionProperties> EnumerateDeviceExtensions(VkPhysicalDevice PhysicalDevice) {
    u32 DeviceExtensionCount = 0;
    vkEnumerateDeviceExtensionProperties(PhysicalDevice, nullptr, &DeviceExtensionCount, nullptr);
    std::vector<VkExtensionProperties> DeviceExtensions(DeviceExtensionCount);
    if (DeviceExtensionCount > 0) {
        vkEnumerateDeviceExtensionProperties(PhysicalDevice, nullptr, &DeviceExtensionCount, DeviceExtensions.data());
    }
    return DeviceExtensions;
}

[[nodiscard]] std::vector<VkQueueFamilyProperties> EnumerateQueueFamilies(VkPhysicalDevice PhysicalDevice) {
    u32 QueueFamilyCount = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(PhysicalDevice, &QueueFamilyCount, nullptr);
    std::vector<VkQueueFamilyProperties> QueueProps(QueueFamilyCount);
    if (QueueFamilyCount > 0) {
        vkGetPhysicalDeviceQueueFamilyProperties(PhysicalDevice, &QueueFamilyCount, QueueProps.data());
    }
    return QueueProps;
}

// The instance extensions the window system needs for a swapchain (none for a headless device).
[[nodiscard]] core::Result<void> AddSwapchainInstanceExtensions(
    const DeviceConfig& Config,
    std::vector<const char*>& EnabledInstanceExtensions
) {
    if (!Config.EnableSwapchain) {
        return {};
    }
#if defined(PLANA_HEADLESS_ONLY)
    (void)EnabledInstanceExtensions;
    return core::Fail(core::ErrorCode::Unsupported, "EnableSwapchain=true is unsupported when PLANA_HEADLESS_ONLY=ON");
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
    return {};
#endif
}

// Creates the Vulkan 1.3 instance, with the validation layer and its message callback when asked for and present.
[[nodiscard]] core::Result<void> CreateInstance(DeviceImplState& State, const DeviceConfig& Config) {
    const std::vector<VkLayerProperties> AvailableLayers = EnumerateInstanceLayers();
    const std::vector<VkExtensionProperties> AvailableExtensions = EnumerateInstanceExtensions(nullptr);

    std::vector<const char*> EnabledLayers;
    std::vector<const char*> EnabledInstanceExtensions;
    bool HasDebugUtilities = HasExtension(AvailableExtensions, VK_EXT_DEBUG_UTILS_EXTENSION_NAME);

    if (Config.EnableValidation && HasLayer(AvailableLayers, ValidationLayerName)) {
        EnabledLayers.push_back(ValidationLayerName);
        State.ValidationEnabled = true;
        if (!HasDebugUtilities) {
            HasDebugUtilities =
                HasExtension(EnumerateInstanceExtensions(ValidationLayerName), VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
        }
    } else if (Config.EnableValidation) {
        PLANA_LOG_WARN("VK_LAYER_KHRONOS_validation requested but not found by loader");
    }

    const bool UseDebugMessenger = State.ValidationEnabled && HasDebugUtilities;
    if (UseDebugMessenger) {
        EnabledInstanceExtensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
    }
    if (core::Result<void> Added = AddSwapchainInstanceExtensions(Config, EnabledInstanceExtensions); !Added) {
        return Added;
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
    DebugCreateInfo.pUserData = &State;

    VkInstanceCreateInfo InstanceInfo{};
    InstanceInfo.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    InstanceInfo.pApplicationInfo = &AppInfo;
    InstanceInfo.enabledLayerCount = static_cast<u32>(EnabledLayers.size());
    InstanceInfo.ppEnabledLayerNames = EnabledLayers.empty() ? nullptr : EnabledLayers.data();
    InstanceInfo.enabledExtensionCount = static_cast<u32>(EnabledInstanceExtensions.size());
    InstanceInfo.ppEnabledExtensionNames =
        EnabledInstanceExtensions.empty() ? nullptr : EnabledInstanceExtensions.data();
    if (UseDebugMessenger) {
        InstanceInfo.pNext = &DebugCreateInfo;
    }

    if (vkCreateInstance(&InstanceInfo, nullptr, &State.Instance) != VK_SUCCESS) {
        return core::Fail(core::ErrorCode::DeviceLost, "vkCreateInstance (Vulkan 1.3) failed");
    }
    volkLoadInstance(State.Instance);

    if (UseDebugMessenger && vkCreateDebugUtilsMessengerEXT != nullptr) {
        (void)vkCreateDebugUtilsMessengerEXT(State.Instance, &DebugCreateInfo, nullptr, &State.DebugMessenger);
    }
    return {};
}

// Whether the adapter has every Vulkan 1.1-1.3 feature the renderer relies on.
[[nodiscard]] bool HasRequiredFeatures(VkPhysicalDevice Candidate) {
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

// The first queue family that does graphics and compute (and presents to the surface when there is one).
[[nodiscard]] std::optional<u32> FindGraphicsQueueFamily(
    VkPhysicalDevice Candidate,
    VkSurfaceKHR Surface,
    bool NeedsPresent
) {
    const std::vector<VkQueueFamilyProperties> QueueProps = EnumerateQueueFamilies(Candidate);
    for (u32 QIndex = 0; QIndex < QueueProps.size(); ++QIndex) {
        const VkQueueFlags RequiredFlags = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT;
        if ((QueueProps[QIndex].queueFlags & RequiredFlags) != RequiredFlags) {
            continue;
        }
        if (NeedsPresent) {
            VkBool32 SupportsPresent = VK_FALSE;
            vkGetPhysicalDeviceSurfaceSupportKHR(Candidate, QIndex, Surface, &SupportsPresent);
            if (SupportsPresent == VK_FALSE) {
                continue;
            }
        }
        return QIndex;
    }
    return std::nullopt;
}

// Picks the best usable adapter: a software one when preferred, else discrete over integrated over others.
[[nodiscard]] core::Result<void> PickPhysicalDevice(DeviceImplState& State, const DeviceConfig& Config) {
    u32 PhysicalCount = 0;
    vkEnumeratePhysicalDevices(State.Instance, &PhysicalCount, nullptr);
    if (PhysicalCount == 0) {
        return core::Fail(core::ErrorCode::Unsupported, "No Vulkan physical devices detected");
    }
    std::vector<VkPhysicalDevice> PhysicalDevices(PhysicalCount);
    vkEnumeratePhysicalDevices(State.Instance, &PhysicalCount, PhysicalDevices.data());

    i32 BestScore = -1;
    for (VkPhysicalDevice Candidate : PhysicalDevices) {
        VkPhysicalDeviceProperties Props{};
        vkGetPhysicalDeviceProperties(Candidate, &Props);
        if (Props.apiVersion < VK_API_VERSION_1_3 || !HasRequiredFeatures(Candidate)) {
            continue;
        }
        if (Config.EnableSwapchain &&
            !HasExtension(EnumerateDeviceExtensions(Candidate), VK_KHR_SWAPCHAIN_EXTENSION_NAME)) {
            continue;
        }
        const std::optional<u32> QueueFamily =
            FindGraphicsQueueFamily(Candidate, State.Surface, Config.EnableSwapchain);
        if (!QueueFamily.has_value()) {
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
            State.PhysicalDevice = Candidate;
            State.GraphicsQueueFamily = *QueueFamily;
        }
    }
    if (State.PhysicalDevice == VK_NULL_HANDLE) {
        return core::Fail(core::ErrorCode::Unsupported, "No Vulkan 1.3 capable physical device found");
    }
    return {};
}

// The chosen adapter's limits the later setup steps need.
struct AdapterLimits {
    f32 MaxSamplerAnisotropy = 1.0f;
    u32 MaxUpdateAfterBindSamplers = 0;
    u32 MaxUpdateAfterBindStorageBuffers = 0;
};

// Fills State.Properties from the chosen adapter and returns the limits later steps need.
[[nodiscard]] AdapterLimits ReadAdapterProperties(DeviceImplState& State) {
    VkPhysicalDeviceVulkan12Properties Props12{
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES,
        .driverID = VK_DRIVER_ID_NVIDIA_PROPRIETARY,
    };
    VkPhysicalDeviceProperties2 Props2{};
    Props2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    Props2.pNext = &Props12;
    vkGetPhysicalDeviceProperties2(State.PhysicalDevice, &Props2);

    const VkPhysicalDeviceProperties& RawProps = Props2.properties;
    DeviceProperties& Properties = State.Properties;
    Properties.DeviceName = RawProps.deviceName;
    Properties.VendorId = RawProps.vendorID;
    Properties.DeviceId = RawProps.deviceID;
    Properties.ApiVersionMajor = VK_API_VERSION_MAJOR(RawProps.apiVersion);
    Properties.ApiVersionMinor = VK_API_VERSION_MINOR(RawProps.apiVersion);
    Properties.ApiVersionPatch = VK_API_VERSION_PATCH(RawProps.apiVersion);
    Properties.IsDiscreteGpu = (RawProps.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU);
    Properties.IsSoftwareRasterizer = (RawProps.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU);
    Properties.SupportsDynamicRendering = true;
    Properties.SupportsSynchronization2 = true;
    Properties.SupportsBindless = true;
    Properties.SupportsBufferDeviceAddress = true;
    Properties.TimestampPeriodNs = RawProps.limits.timestampPeriod;
    Properties.MaxStorageBufferRange = static_cast<u64>(RawProps.limits.maxStorageBufferRange);

    const std::vector<VkQueueFamilyProperties> FinalQueueProps = EnumerateQueueFamilies(State.PhysicalDevice);
    Properties.SupportsTimestampQueries = (State.GraphicsQueueFamily < FinalQueueProps.size()) &&
        (FinalQueueProps[State.GraphicsQueueFamily].timestampValidBits > 0) && (RawProps.limits.timestampPeriod > 0.0f);
    return AdapterLimits{
        .MaxSamplerAnisotropy = RawProps.limits.maxSamplerAnisotropy,
        .MaxUpdateAfterBindSamplers = Props12.maxPerStageDescriptorUpdateAfterBindSamplers,
        .MaxUpdateAfterBindStorageBuffers = Props12.maxPerStageDescriptorUpdateAfterBindStorageBuffers,
    };
}

// Turns on the optional 1.0 features the adapter has and records which ones are on.
void EnableOptionalCoreFeatures(
    const VkPhysicalDeviceFeatures& Supported10,
    const AdapterLimits& Limits,
    VkPhysicalDeviceFeatures& Enable10,
    DeviceProperties& Properties
) {
    if (Supported10.fillModeNonSolid == VK_TRUE) {
        Enable10.fillModeNonSolid = VK_TRUE;
        Properties.SupportsWireframe = true;
    }
    if (Supported10.multiDrawIndirect == VK_TRUE) {
        Enable10.multiDrawIndirect = VK_TRUE;
        Properties.SupportsMultiDrawIndirect = true;
    }
    if (Supported10.drawIndirectFirstInstance == VK_TRUE) {
        Enable10.drawIndirectFirstInstance = VK_TRUE;
    }
    if (Supported10.samplerAnisotropy == VK_TRUE) {
        Enable10.samplerAnisotropy = VK_TRUE;
        Properties.SupportsSamplerAnisotropy = true;
        Properties.MaxSamplerAnisotropy = Limits.MaxSamplerAnisotropy;
    }
    if (Supported10.depthClamp == VK_TRUE) {
        Enable10.depthClamp = VK_TRUE;
        Properties.SupportsDepthClamp = true;
    }
    if (Supported10.imageCubeArray == VK_TRUE) {
        Enable10.imageCubeArray = VK_TRUE;
    }
    if (Supported10.textureCompressionBC == VK_TRUE) {
        Enable10.textureCompressionBC = VK_TRUE;
    } else {
        PLANA_LOG_WARN("The GPU has no BC texture compression: cooked textures draw as the fallback texture");
    }
}

// Creates the logical device and its graphics queue with the required features, the optional ones the adapter has,
// and ray queries when supported.
[[nodiscard]] core::Result<void> CreateLogicalDevice(
    DeviceImplState& State,
    const DeviceConfig& Config,
    const AdapterLimits& Limits
) {
    const f32 QueuePriority = 1.0f;
    VkDeviceQueueCreateInfo QueueInfo{};
    QueueInfo.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    QueueInfo.queueFamilyIndex = State.GraphicsQueueFamily;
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
    vkGetPhysicalDeviceFeatures2(State.PhysicalDevice, &Supported2);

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
        State.Properties.SupportsDrawIndirectCount = true;
    }

    VkPhysicalDeviceVulkan11Features Enable11{};
    Enable11.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES;
    Enable11.pNext = &Enable12;
    if (Supported11.shaderDrawParameters == VK_TRUE) {
        Enable11.shaderDrawParameters = VK_TRUE;
    }

    VkPhysicalDeviceFeatures Enable10{};
    EnableOptionalCoreFeatures(Supported2.features, Limits, Enable10, State.Properties);

    std::vector<const char*> EnabledDeviceExtensions;
    if (Config.EnableSwapchain) {
        EnabledDeviceExtensions.push_back(VK_KHR_SWAPCHAIN_EXTENSION_NAME);
    }

    VkPhysicalDeviceAccelerationStructureFeaturesKHR EnableAccelerationStructure{};
    EnableAccelerationStructure.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR;
    VkPhysicalDeviceRayQueryFeaturesKHR EnableRayQuery{};
    EnableRayQuery.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR;
    void* DeviceFeatureChain = &Enable11;
    if (FindRayQuerySupport(State.PhysicalDevice)) {
        EnabledDeviceExtensions.push_back(VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME);
        EnabledDeviceExtensions.push_back(VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME);
        EnabledDeviceExtensions.push_back(VK_KHR_RAY_QUERY_EXTENSION_NAME);
        EnableAccelerationStructure.accelerationStructure = VK_TRUE;
        EnableAccelerationStructure.descriptorBindingAccelerationStructureUpdateAfterBind = VK_TRUE;
        EnableAccelerationStructure.pNext = &Enable11;
        EnableRayQuery.rayQuery = VK_TRUE;
        EnableRayQuery.pNext = &EnableAccelerationStructure;
        DeviceFeatureChain = &EnableRayQuery;
        State.Properties.SupportsRayQuery = true;

        VkPhysicalDeviceAccelerationStructurePropertiesKHR AccelerationStructureProperties{};
        AccelerationStructureProperties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR;
        VkPhysicalDeviceProperties2 RayProperties2{};
        RayProperties2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
        RayProperties2.pNext = &AccelerationStructureProperties;
        vkGetPhysicalDeviceProperties2(State.PhysicalDevice, &RayProperties2);
        State.ScratchAlignmentBytes =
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

    if (vkCreateDevice(State.PhysicalDevice, &DeviceInfo, nullptr, &State.LogicalDevice) != VK_SUCCESS) {
        return core::Fail(core::ErrorCode::DeviceLost, "vkCreateDevice failed");
    }
    volkLoadDevice(State.LogicalDevice);
    vkGetDeviceQueue(State.LogicalDevice, State.GraphicsQueueFamily, 0, &State.GraphicsQueue);
    return {};
}

[[nodiscard]] core::Result<void> CreateAllocator(DeviceImplState& State) {
    VmaVulkanFunctions VmaFunctions{};
    VmaFunctions.vkGetInstanceProcAddr = vkGetInstanceProcAddr;
    VmaFunctions.vkGetDeviceProcAddr = vkGetDeviceProcAddr;

    VmaAllocatorCreateInfo AllocationInfo{};
    AllocationInfo.flags = VMA_ALLOCATOR_CREATE_BUFFER_DEVICE_ADDRESS_BIT;
    AllocationInfo.vulkanApiVersion = VK_API_VERSION_1_3;
    AllocationInfo.physicalDevice = State.PhysicalDevice;
    AllocationInfo.device = State.LogicalDevice;
    AllocationInfo.instance = State.Instance;
    AllocationInfo.pVulkanFunctions = &VmaFunctions;

    if (vmaCreateAllocator(&AllocationInfo, &State.Allocator) != VK_SUCCESS) {
        return core::Fail(core::ErrorCode::DeviceLost, "vmaCreateAllocator failed");
    }
    return {};
}

// One frame-in-flight slot: its command pool and buffer, fence, image-available semaphore and timestamp pool.
[[nodiscard]] core::Result<void> CreateFrameSyncSlot(
    DeviceImplState& State,
    const VkCommandPoolCreateInfo& PoolInfo,
    const VkCommandBufferAllocateInfo& CommandAllocateInfo,
    FrameSyncSlot& Frame
) {
    if (vkCreateCommandPool(State.LogicalDevice, &PoolInfo, nullptr, &Frame.CommandPool) != VK_SUCCESS) {
        return core::Fail(core::ErrorCode::DeviceLost, "vkCreateCommandPool failed");
    }
    VkCommandBufferAllocateInfo FrameCommandAllocateInfo = CommandAllocateInfo;
    FrameCommandAllocateInfo.commandPool = Frame.CommandPool;
    if (vkAllocateCommandBuffers(State.LogicalDevice, &FrameCommandAllocateInfo, &Frame.CommandBuffer) != VK_SUCCESS) {
        return core::Fail(core::ErrorCode::DeviceLost, "vkAllocateCommandBuffers failed");
    }

    VkFenceCreateInfo SignaledFenceInfo{};
    SignaledFenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    SignaledFenceInfo.flags = VK_FENCE_CREATE_SIGNALED_BIT;
    if (vkCreateFence(State.LogicalDevice, &SignaledFenceInfo, nullptr, &Frame.InFlightFence) != VK_SUCCESS) {
        return core::Fail(core::ErrorCode::DeviceLost, "vkCreateFence failed");
    }

    VkSemaphoreCreateInfo BinarySemaphoreInfo{};
    BinarySemaphoreInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    if (vkCreateSemaphore(State.LogicalDevice, &BinarySemaphoreInfo, nullptr, &Frame.ImageAvailableSemaphore) !=
        VK_SUCCESS) {
        return core::Fail(core::ErrorCode::DeviceLost, "vkCreateSemaphore failed");
    }

    if (State.Properties.SupportsTimestampQueries) {
        VkQueryPoolCreateInfo QueryInfo{};
        QueryInfo.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
        QueryInfo.queryType = VK_QUERY_TYPE_TIMESTAMP;
        QueryInfo.queryCount = FrameSyncSlot::MaxTimestampQueries;
        if (vkCreateQueryPool(State.LogicalDevice, &QueryInfo, nullptr, &Frame.TimestampPool) != VK_SUCCESS) {
            Frame.TimestampPool = VK_NULL_HANDLE;
            State.Properties.SupportsTimestampQueries = false;
        }
    }
    return {};
}

// The immediate-submit command buffer and fence, the frame timeline semaphore, and every frame-in-flight slot.
[[nodiscard]] core::Result<void> CreateCommandAndSyncObjects(DeviceImplState& State) {
    VkCommandPoolCreateInfo PoolInfo{};
    PoolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    PoolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    PoolInfo.queueFamilyIndex = State.GraphicsQueueFamily;

    if (vkCreateCommandPool(State.LogicalDevice, &PoolInfo, nullptr, &State.ImmediatePool) != VK_SUCCESS) {
        return core::Fail(core::ErrorCode::DeviceLost, "vkCreateCommandPool failed");
    }

    VkCommandBufferAllocateInfo CommandAllocateInfo{};
    CommandAllocateInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    CommandAllocateInfo.commandPool = State.ImmediatePool;
    CommandAllocateInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    CommandAllocateInfo.commandBufferCount = 1;
    if (vkAllocateCommandBuffers(State.LogicalDevice, &CommandAllocateInfo, &State.ImmediateCommand) != VK_SUCCESS) {
        return core::Fail(core::ErrorCode::DeviceLost, "vkAllocateCommandBuffers failed");
    }

    VkFenceCreateInfo ImmediateFenceInfo{};
    ImmediateFenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    if (vkCreateFence(State.LogicalDevice, &ImmediateFenceInfo, nullptr, &State.ImmediateFence) != VK_SUCCESS) {
        return core::Fail(core::ErrorCode::DeviceLost, "vkCreateFence failed");
    }

    VkSemaphoreTypeCreateInfo TimelineType{};
    TimelineType.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO;
    TimelineType.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    TimelineType.initialValue = 0;

    VkSemaphoreCreateInfo TimelineInfo{};
    TimelineInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    TimelineInfo.pNext = &TimelineType;
    if (vkCreateSemaphore(State.LogicalDevice, &TimelineInfo, nullptr, &State.TimelineSemaphore) != VK_SUCCESS) {
        return core::Fail(core::ErrorCode::DeviceLost, "vkCreateSemaphore failed");
    }

    for (FrameSyncSlot& Frame : State.Frames) {
        if (core::Result<void> Created = CreateFrameSyncSlot(State, PoolInfo, CommandAllocateInfo, Frame); !Created) {
            return Created;
        }
    }
    return {};
}

// The one bindless descriptor set (textures, buffers, cubemaps, shadow arrays, and the scene acceleration structure
// with ray queries), sized to half of what the adapter allows per stage.
[[nodiscard]] core::Result<void> CreateBindlessDescriptors(DeviceImplState& State, const AdapterLimits& Limits) {
    const u32 TotalSafeSamplers = std::max<u32>(64u, Limits.MaxUpdateAfterBindSamplers / 2u);
    const u32 MaxSafeBuffers = std::max<u32>(64u, Limits.MaxUpdateAfterBindStorageBuffers / 2u);

    State.MaxBindlessTextures = std::min<u32>(4096u, (TotalSafeSamplers * 3u) / 4u);
    const u32 RemainingSamplers = std::max<u32>(16u, TotalSafeSamplers - State.MaxBindlessTextures);
    State.MaxBindlessCubemaps = std::min<u32>(256u, std::max<u32>(8u, RemainingSamplers / 2u));
    State.MaxBindlessShadowArrays = std::min<u32>(128u, std::max<u32>(4u, RemainingSamplers / 4u));
    State.MaxBindlessBuffers = std::min<u32>(2048u, MaxSafeBuffers);

    const VkShaderStageFlags AllBindlessStages = VK_SHADER_STAGE_ALL_GRAPHICS | VK_SHADER_STAGE_COMPUTE_BIT;

    std::array<VkDescriptorSetLayoutBinding, 5> BindlessBindings{};
    BindlessBindings[0] = {
        .binding = 0,
        .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
        .descriptorCount = State.MaxBindlessTextures,
        .stageFlags = AllBindlessStages,
    };
    BindlessBindings[1] = {
        .binding = 1,
        .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
        .descriptorCount = State.MaxBindlessBuffers,
        .stageFlags = AllBindlessStages,
    };
    BindlessBindings[2] = {
        .binding = 2,
        .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
        .descriptorCount = State.MaxBindlessCubemaps,
        .stageFlags = AllBindlessStages,
    };
    BindlessBindings[3] = {
        .binding = 3,
        .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
        .descriptorCount = State.MaxBindlessShadowArrays,
        .stageFlags = AllBindlessStages,
    };

    BindlessBindings[4] = {
        .binding = 4,
        .descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR,
        .descriptorCount = 1,
        .stageFlags = AllBindlessStages,
    };
    const u32 BindlessBindingCount = State.Properties.SupportsRayQuery ? 5u : 4u;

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

    if (vkCreateDescriptorSetLayout(State.LogicalDevice, &SetLayoutInfo, nullptr, &State.BindlessLayout) !=
        VK_SUCCESS) {
        return core::Fail(core::ErrorCode::DeviceLost, "vkCreateDescriptorSetLayout failed");
    }

    const u32 CombinedSamplerPoolTotal =
        State.MaxBindlessTextures + State.MaxBindlessCubemaps + State.MaxBindlessShadowArrays;

    const std::array<VkDescriptorPoolSize, 3> PoolSizes = {
        VkDescriptorPoolSize{
            .type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
            .descriptorCount = CombinedSamplerPoolTotal,
        },
        VkDescriptorPoolSize{
            .type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
            .descriptorCount = State.MaxBindlessBuffers,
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
    DescriptorPoolInfo.poolSizeCount = State.Properties.SupportsRayQuery ? 3u : 2u;
    DescriptorPoolInfo.pPoolSizes = PoolSizes.data();

    if (vkCreateDescriptorPool(State.LogicalDevice, &DescriptorPoolInfo, nullptr, &State.BindlessPool) != VK_SUCCESS) {
        return core::Fail(core::ErrorCode::DeviceLost, "vkCreateDescriptorPool failed");
    }

    VkDescriptorSetAllocateInfo DescriptorAllocator{};
    DescriptorAllocator.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    DescriptorAllocator.descriptorPool = State.BindlessPool;
    DescriptorAllocator.descriptorSetCount = 1;
    DescriptorAllocator.pSetLayouts = &State.BindlessLayout;

    if (vkAllocateDescriptorSets(State.LogicalDevice, &DescriptorAllocator, &State.BindlessSet) != VK_SUCCESS) {
        return core::Fail(core::ErrorCode::DeviceLost, "vkAllocateDescriptorSets failed");
    }
    return {};
}

// The window surface and swapchain steps of Initialize, which only a windowed device has.
[[nodiscard]] core::Result<void> CreateWindowSurface(DeviceImplState& State, const DeviceConfig& Config) {
#if defined(PLANA_HEADLESS_ONLY)
    (void)State;
    (void)Config;
#else
    auto* Window = static_cast<SDL_Window*>(Config.TargetPlatform->GetNativeWindowHandle());
    if (!SDL_Vulkan_CreateSurface(Window, State.Instance, nullptr, &State.Surface)) {
        return core::Fail(
            core::ErrorCode::DeviceLost,
            std::format("SDL_Vulkan_CreateSurface failed: {}", SDL_GetError())
        );
    }
#endif
    return {};
}

}  // namespace

Device::Device()
    : Impl(std::make_unique<ImplState>()) {}

Device::~Device() {
    Shutdown();
}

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
    if (core::Result<void> Created = CreateInstance(*Impl, Config); !Created) {
        return Created;
    }

    // From here on a failure tears down what was already created.
    const auto ShutdownOnFailure = [this](core::Result<void> Step) {
        if (!Step) {
            Shutdown();
        }
        return Step;
    };
    if (Config.EnableSwapchain) {
        if (core::Result<void> Created = ShutdownOnFailure(CreateWindowSurface(*Impl, Config)); !Created) {
            return Created;
        }
    }
    if (core::Result<void> Picked = ShutdownOnFailure(PickPhysicalDevice(*Impl, Config)); !Picked) {
        return Picked;
    }
    const AdapterLimits Limits = ReadAdapterProperties(*Impl);
    if (core::Result<void> Created = ShutdownOnFailure(CreateLogicalDevice(*Impl, Config, Limits)); !Created) {
        return Created;
    }
    if (core::Result<void> Created = ShutdownOnFailure(CreateAllocator(*Impl)); !Created) {
        return Created;
    }
    if (core::Result<void> Created = ShutdownOnFailure(CreateCommandAndSyncObjects(*Impl)); !Created) {
        return Created;
    }
    if (core::Result<void> Created = ShutdownOnFailure(CreateBindlessDescriptors(*Impl, Limits)); !Created) {
        return Created;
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
    return core::Json{
        {"subsystem", "plana::rhi::Device"},
        {"initialized", Impl->Initialized},
        {"validation_enabled", Impl->ValidationEnabled},
        {"has_swapchain", Impl->Swapchain != VK_NULL_HANDLE},
        {"swapchain_width", Impl->SwapchainWidth},
        {"swapchain_height", Impl->SwapchainHeight},
        {"swapchain_format", core::EnumName(Impl->SwapchainRhiFormat)},
        {"completed_timeline_value", GetCompletedTimelineValue()},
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
