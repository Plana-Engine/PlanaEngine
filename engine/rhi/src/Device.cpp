#include "plana/rhi/Device.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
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
    _putenv_s(Name, Value.c_str());
#else
    setenv(Name, Value.c_str(), 1);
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

    std::string LayerPath = platform::ReadEnvironmentVariable("VK_ADD_LAYER_PATH");
    for (const std::filesystem::path& Directory : CandidateDirs) {
        const std::string DirectoryString = Directory.string();
        if (!std::filesystem::exists(Directory / "VkLayer_khronos_validation.json", Ec) ||
            LayerPath.contains(DirectoryString)) {
            continue;
        }
        if (!LayerPath.empty()) {
            LayerPath.push_back(PathSeparator);
        }
        LayerPath.append(DirectoryString);
    }
    if (!LayerPath.empty()) {
        SetEnvironmentVar("VK_ADD_LAYER_PATH", LayerPath);
    }
}

bool HasLayer(const std::vector<VkLayerProperties>& Layers, const char* Name) {
    return std::ranges::any_of(Layers, [Name](const VkLayerProperties& Prop) {
        return std::string_view(Prop.layerName) == Name;
    });
}

bool HasExtension(const std::vector<VkExtensionProperties>& Extensions, const char* Name) {
    return std::ranges::any_of(Extensions, [Name](const VkExtensionProperties& Prop) {
        return std::string_view(Prop.extensionName) == Name;
    });
}

VKAPI_ATTR VkBool32 VKAPI_CALL DebugUtilitiesMessengerCallback(
    VkDebugUtilsMessageSeverityFlagBitsEXT Severity,
    VkDebugUtilsMessageTypeFlagsEXT MessageType,
    const VkDebugUtilsMessengerCallbackDataEXT* CallbackData,
    void* UserData
) {
    if (UserData == nullptr || CallbackData == nullptr || CallbackData->pMessage == nullptr) {
        return VK_FALSE;
    }
    const bool IsError = (Severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) != 0;
    const bool IsWarning = !IsError && (Severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT) != 0;
    const bool FromLoader = MessageType == VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT &&
        CallbackData->pMessageIdName != nullptr && std::string_view(CallbackData->pMessageIdName) == "Loader Message";
    if (FromLoader && !IsError) {
        return VK_FALSE;
    }

    const std::string Message(CallbackData->pMessage);
    if (IsError) {
        PLANA_LOG_ERROR("{}", Message);
    } else if (IsWarning) {
        PLANA_LOG_WARN("{}", Message);
    }

    auto* State = static_cast<DeviceImplState*>(UserData);
    std::scoped_lock Lock(State->ValidationMutex);
    ValidationStats& Stats = State->Validation;
    (IsError ? Stats.ErrorCount : IsWarning ? Stats.WarningCount : Stats.InfoCount) += 1;
    constexpr usize MaxKeptMessages = 64;
    if ((IsError || IsWarning) && Stats.Messages.size() < MaxKeptMessages) {
        Stats.Messages.push_back((IsError ? "[ERROR] " : "[WARN] ") + Message);
    }
    return VK_FALSE;
}

[[nodiscard]] std::vector<VkLayerProperties> EnumerateInstanceLayers() {
    u32 LayerCount = 0;
    vkEnumerateInstanceLayerProperties(&LayerCount, nullptr);
    std::vector<VkLayerProperties> AvailableLayers(LayerCount);
    vkEnumerateInstanceLayerProperties(&LayerCount, AvailableLayers.data());
    return AvailableLayers;
}

[[nodiscard]] std::vector<VkExtensionProperties> EnumerateInstanceExtensions(const char* LayerName) {
    u32 ExtensionCount = 0;
    vkEnumerateInstanceExtensionProperties(LayerName, &ExtensionCount, nullptr);
    std::vector<VkExtensionProperties> AvailableExtensions(ExtensionCount);
    vkEnumerateInstanceExtensionProperties(LayerName, &ExtensionCount, AvailableExtensions.data());
    return AvailableExtensions;
}

[[nodiscard]] std::vector<VkExtensionProperties> EnumerateDeviceExtensions(VkPhysicalDevice PhysicalDevice) {
    u32 DeviceExtensionCount = 0;
    vkEnumerateDeviceExtensionProperties(PhysicalDevice, nullptr, &DeviceExtensionCount, nullptr);
    std::vector<VkExtensionProperties> DeviceExtensions(DeviceExtensionCount);
    vkEnumerateDeviceExtensionProperties(PhysicalDevice, nullptr, &DeviceExtensionCount, DeviceExtensions.data());
    return DeviceExtensions;
}

[[nodiscard]] std::vector<VkQueueFamilyProperties> EnumerateQueueFamilies(VkPhysicalDevice PhysicalDevice) {
    u32 QueueFamilyCount = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(PhysicalDevice, &QueueFamilyCount, nullptr);
    std::vector<VkQueueFamilyProperties> QueueProps(QueueFamilyCount);
    vkGetPhysicalDeviceQueueFamilyProperties(PhysicalDevice, &QueueFamilyCount, QueueProps.data());
    return QueueProps;
}

[[nodiscard]] core::Result<void> AddSwapchainInstanceExtensions(
    const DeviceConfig& Config,
    [[maybe_unused]] std::vector<const char*>& EnabledInstanceExtensions
) {
    if (!Config.EnableSwapchain) {
        return {};
    }
#if defined(PLANA_HEADLESS_ONLY)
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
    InstanceInfo.ppEnabledLayerNames = EnabledLayers.data();
    InstanceInfo.enabledExtensionCount = static_cast<u32>(EnabledInstanceExtensions.size());
    InstanceInfo.ppEnabledExtensionNames = EnabledInstanceExtensions.data();
    if (UseDebugMessenger) {
        InstanceInfo.pNext = &DebugCreateInfo;
    }

    if (vkCreateInstance(&InstanceInfo, nullptr, &State.Instance) != VK_SUCCESS) {
        return core::Fail(core::ErrorCode::DeviceLost, "vkCreateInstance (Vulkan 1.3) failed");
    }
    volkLoadInstance(State.Instance);

    if (UseDebugMessenger && vkCreateDebugUtilsMessengerEXT != nullptr) {
        vkCreateDebugUtilsMessengerEXT(State.Instance, &DebugCreateInfo, nullptr, &State.DebugMessenger);
    }
    return {};
}

constexpr std::array<const char*, 3> RayQueryExtensions = {
    VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME,
    VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME,
    VK_KHR_RAY_QUERY_EXTENSION_NAME,
};

[[nodiscard]] bool SupportsRayQuery(VkPhysicalDevice PhysicalDevice) {
    const std::vector<VkExtensionProperties> Extensions = EnumerateDeviceExtensions(PhysicalDevice);
    const bool HasExtensions = std::ranges::all_of(RayQueryExtensions, [&](const char* Name) {
        return HasExtension(Extensions, Name);
    });
    if (!HasExtensions) {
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

[[nodiscard]] i32 ScoreAdapter(VkPhysicalDeviceType Type, bool PreferSoftware) noexcept {
    if (PreferSoftware && Type == VK_PHYSICAL_DEVICE_TYPE_CPU) {
        return 3;
    }
    if (Type == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) {
        return 2;
    }
    return Type == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 1 : 0;
}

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

        const i32 Score = ScoreAdapter(Props.deviceType, Config.PreferSoftwareAdapter);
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

struct AdapterLimits {
    f32 MaxSamplerAnisotropy = 1.0f;
    u32 MaxUpdateAfterBindSamplers = 0;
    u32 MaxUpdateAfterBindStorageBuffers = 0;
};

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

// Turns on what the adapter has of the optional features, and records it in Properties.
[[nodiscard]] VkPhysicalDeviceFeatures EnableCoreFeatures(
    const VkPhysicalDeviceFeatures& Supported,
    const AdapterLimits& Limits,
    DeviceProperties& Properties
) {
    if (Supported.textureCompressionBC != VK_TRUE) {
        PLANA_LOG_WARN("The GPU has no BC texture compression: cooked textures draw as the fallback texture");
    }
    Properties.SupportsWireframe = Supported.fillModeNonSolid == VK_TRUE;
    Properties.SupportsMultiDrawIndirect = Supported.multiDrawIndirect == VK_TRUE;
    Properties.SupportsDepthClamp = Supported.depthClamp == VK_TRUE;
    Properties.SupportsSamplerAnisotropy = Supported.samplerAnisotropy == VK_TRUE;
    if (Properties.SupportsSamplerAnisotropy) {
        Properties.MaxSamplerAnisotropy = Limits.MaxSamplerAnisotropy;
    }

    VkPhysicalDeviceFeatures Enabled{};
    Enabled.drawIndirectFirstInstance = VK_TRUE;
    Enabled.fillModeNonSolid = Supported.fillModeNonSolid;
    Enabled.multiDrawIndirect = Supported.multiDrawIndirect;
    Enabled.depthClamp = Supported.depthClamp;
    Enabled.samplerAnisotropy = Supported.samplerAnisotropy;
    Enabled.imageCubeArray = Supported.imageCubeArray;
    Enabled.textureCompressionBC = Supported.textureCompressionBC;
    return Enabled;
}

[[nodiscard]] u32 ReadScratchAlignment(VkPhysicalDevice PhysicalDevice) {
    VkPhysicalDeviceAccelerationStructurePropertiesKHR AccelerationStructure{};
    AccelerationStructure.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR;
    VkPhysicalDeviceProperties2 Properties{};
    Properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    Properties.pNext = &AccelerationStructure;
    vkGetPhysicalDeviceProperties2(PhysicalDevice, &Properties);
    return std::max(1u, AccelerationStructure.minAccelerationStructureScratchOffsetAlignment);
}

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

    VkPhysicalDeviceVulkan12Features Supported12{};
    Supported12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
    VkPhysicalDeviceFeatures2 Supported2{};
    Supported2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    Supported2.pNext = &Supported12;
    vkGetPhysicalDeviceFeatures2(State.PhysicalDevice, &Supported2);

    VkPhysicalDeviceVulkan13Features Enable13{};
    Enable13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
    Enable13.dynamicRendering = VK_TRUE;
    Enable13.synchronization2 = VK_TRUE;

    VkPhysicalDeviceVulkan12Features Enable12{};
    Enable12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
    Enable12.pNext = &Enable13;
    Enable12.drawIndirectCount = Supported12.drawIndirectCount;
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
    State.Properties.SupportsDrawIndirectCount = Supported12.drawIndirectCount == VK_TRUE;

    VkPhysicalDeviceVulkan11Features Enable11{};
    Enable11.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES;
    Enable11.pNext = &Enable12;
    Enable11.shaderDrawParameters = VK_TRUE;

    const VkPhysicalDeviceFeatures Enable10 = EnableCoreFeatures(Supported2.features, Limits, State.Properties);

    std::vector<const char*> EnabledDeviceExtensions;
    if (Config.EnableSwapchain) {
        EnabledDeviceExtensions.push_back(VK_KHR_SWAPCHAIN_EXTENSION_NAME);
    }

    VkPhysicalDeviceAccelerationStructureFeaturesKHR EnableAccelerationStructure{};
    EnableAccelerationStructure.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR;
    EnableAccelerationStructure.pNext = &Enable11;
    EnableAccelerationStructure.accelerationStructure = VK_TRUE;
    EnableAccelerationStructure.descriptorBindingAccelerationStructureUpdateAfterBind = VK_TRUE;
    VkPhysicalDeviceRayQueryFeaturesKHR EnableRayQuery{};
    EnableRayQuery.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR;
    EnableRayQuery.pNext = &EnableAccelerationStructure;
    EnableRayQuery.rayQuery = VK_TRUE;

    State.Properties.SupportsRayQuery = SupportsRayQuery(State.PhysicalDevice);
    void* FeatureChain = &Enable11;
    if (State.Properties.SupportsRayQuery) {
        FeatureChain = &EnableRayQuery;
        EnabledDeviceExtensions
            .insert(EnabledDeviceExtensions.end(), RayQueryExtensions.begin(), RayQueryExtensions.end());
        State.ScratchAlignmentBytes = ReadScratchAlignment(State.PhysicalDevice);
    }

    VkDeviceCreateInfo DeviceInfo{};
    DeviceInfo.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    DeviceInfo.pNext = FeatureChain;
    DeviceInfo.queueCreateInfoCount = 1;
    DeviceInfo.pQueueCreateInfos = &QueueInfo;
    DeviceInfo.pEnabledFeatures = &Enable10;
    DeviceInfo.enabledExtensionCount = static_cast<u32>(EnabledDeviceExtensions.size());
    DeviceInfo.ppEnabledExtensionNames = EnabledDeviceExtensions.data();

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

// A pool with the one command buffer that is recorded from it.
[[nodiscard]] core::Result<void> CreateCommands(
    const DeviceImplState& State,
    VkCommandPool& OutPool,
    VkCommandBuffer& OutCommand
) {
    const VkCommandPoolCreateInfo PoolInfo{
        .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
        .queueFamilyIndex = State.GraphicsQueueFamily,
    };
    if (vkCreateCommandPool(State.LogicalDevice, &PoolInfo, nullptr, &OutPool) != VK_SUCCESS) {
        return core::Fail(core::ErrorCode::DeviceLost, "vkCreateCommandPool failed");
    }
    const VkCommandBufferAllocateInfo CommandInfo{
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = OutPool,
        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
        .commandBufferCount = 1,
    };
    if (vkAllocateCommandBuffers(State.LogicalDevice, &CommandInfo, &OutCommand) != VK_SUCCESS) {
        return core::Fail(core::ErrorCode::DeviceLost, "vkAllocateCommandBuffers failed");
    }
    return {};
}

[[nodiscard]] core::Result<void> CreateFence(
    const DeviceImplState& State,
    VkFenceCreateFlags Flags,
    VkFence& OutFence
) {
    const VkFenceCreateInfo FenceInfo{.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, .flags = Flags};
    if (vkCreateFence(State.LogicalDevice, &FenceInfo, nullptr, &OutFence) != VK_SUCCESS) {
        return core::Fail(core::ErrorCode::DeviceLost, "vkCreateFence failed");
    }
    return {};
}

[[nodiscard]] core::Result<void> CreateFrameSyncSlot(DeviceImplState& State, FrameSyncSlot& Frame) {
    if (core::Result<void> Created = CreateCommands(State, Frame.CommandPool, Frame.CommandBuffer); !Created) {
        return Created;
    }
    // Signaled, because the first frame waits for it as if an earlier frame had used the slot.
    if (core::Result<void> Created = CreateFence(State, VK_FENCE_CREATE_SIGNALED_BIT, Frame.InFlightFence); !Created) {
        return Created;
    }
    Frame.ImageAvailableSemaphore = CreateBinarySemaphore(State);
    if (Frame.ImageAvailableSemaphore == VK_NULL_HANDLE) {
        return core::Fail(core::ErrorCode::DeviceLost, "vkCreateSemaphore failed");
    }
    if (State.Properties.SupportsTimestampQueries) {
        const VkQueryPoolCreateInfo QueryInfo{
            .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
            .queryType = VK_QUERY_TYPE_TIMESTAMP,
            .queryCount = FrameSyncSlot::MaxTimestampQueries,
        };
        State.Properties.SupportsTimestampQueries =
            vkCreateQueryPool(State.LogicalDevice, &QueryInfo, nullptr, &Frame.TimestampPool) == VK_SUCCESS;
    }
    return {};
}

[[nodiscard]] core::Result<void> CreateCommandAndSyncObjects(DeviceImplState& State) {
    if (core::Result<void> Created = CreateCommands(State, State.ImmediatePool, State.ImmediateCommand); !Created) {
        return Created;
    }
    if (core::Result<void> Created = CreateFence(State, 0, State.ImmediateFence); !Created) {
        return Created;
    }

    const VkSemaphoreTypeCreateInfo TimelineType{
        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO,
        .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE,
        .initialValue = 0,
    };
    const VkSemaphoreCreateInfo TimelineInfo{
        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,
        .pNext = &TimelineType,
    };
    if (vkCreateSemaphore(State.LogicalDevice, &TimelineInfo, nullptr, &State.TimelineSemaphore) != VK_SUCCESS) {
        return core::Fail(core::ErrorCode::DeviceLost, "vkCreateSemaphore failed");
    }
    for (FrameSyncSlot& Frame : State.Frames) {
        if (core::Result<void> Created = CreateFrameSyncSlot(State, Frame); !Created) {
            return Created;
        }
    }
    return {};
}

// Shares the descriptors that an adapter lets shaders index between the tables. Half of the limit stays free.
void SetBindlessCapacities(DeviceImplState& State, const AdapterLimits& Limits) {
    const u32 Samplers = std::max(64u, Limits.MaxUpdateAfterBindSamplers / 2u);
    const u32 StorageBuffers = std::max(64u, Limits.MaxUpdateAfterBindStorageBuffers / 2u);
    State.BindlessTextures.Capacity = std::min(4096u, (Samplers * 3u) / 4u);
    const u32 RemainingSamplers = std::max(16u, Samplers - State.BindlessTextures.Capacity);
    State.BindlessCubemaps.Capacity = std::clamp(RemainingSamplers / 2u, 8u, 256u);
    State.BindlessShadowArrays.Capacity = std::clamp(RemainingSamplers / 4u, 4u, 128u);
    State.BindlessBuffers.Capacity = std::min(2048u, StorageBuffers);
}

[[nodiscard]] core::Result<void> CreateBindlessDescriptors(DeviceImplState& State) {
    std::vector<VkDescriptorSetLayoutBinding> Bindings;
    std::vector<VkDescriptorPoolSize> PoolSizes;
    const auto AddBinding = [&](u32 Binding, VkDescriptorType Type, u32 Count) {
        Bindings.push_back(
            VkDescriptorSetLayoutBinding{
                .binding = Binding,
                .descriptorType = Type,
                .descriptorCount = Count,
                .stageFlags = VK_SHADER_STAGE_ALL_GRAPHICS | VK_SHADER_STAGE_COMPUTE_BIT,
            }
        );
        PoolSizes.push_back(VkDescriptorPoolSize{.type = Type, .descriptorCount = Count});
    };
    for (const BindlessTable* Table :
         {&State.BindlessTextures, &State.BindlessBuffers, &State.BindlessCubemaps, &State.BindlessShadowArrays}) {
        AddBinding(Table->Binding, Table->Type, Table->Capacity);
    }
    if (State.Properties.SupportsRayQuery) {
        AddBinding(
            DeviceImplState::SceneAccelerationStructureBinding,
            VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR,
            1
        );
    }

    const std::vector<VkDescriptorBindingFlags> BindingFlags(
        Bindings.size(),
        VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT
    );
    const VkDescriptorSetLayoutBindingFlagsCreateInfo BindingFlagsInfo{
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO,
        .bindingCount = static_cast<u32>(BindingFlags.size()),
        .pBindingFlags = BindingFlags.data(),
    };
    const VkDescriptorSetLayoutCreateInfo LayoutInfo{
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .pNext = &BindingFlagsInfo,
        .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT,
        .bindingCount = static_cast<u32>(Bindings.size()),
        .pBindings = Bindings.data(),
    };
    if (vkCreateDescriptorSetLayout(State.LogicalDevice, &LayoutInfo, nullptr, &State.BindlessLayout) != VK_SUCCESS) {
        return core::Fail(core::ErrorCode::DeviceLost, "vkCreateDescriptorSetLayout failed");
    }

    const VkDescriptorPoolCreateInfo PoolInfo{
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .flags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT,
        .maxSets = 1,
        .poolSizeCount = static_cast<u32>(PoolSizes.size()),
        .pPoolSizes = PoolSizes.data(),
    };
    if (vkCreateDescriptorPool(State.LogicalDevice, &PoolInfo, nullptr, &State.BindlessPool) != VK_SUCCESS) {
        return core::Fail(core::ErrorCode::DeviceLost, "vkCreateDescriptorPool failed");
    }

    const VkDescriptorSetAllocateInfo SetInfo{
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool = State.BindlessPool,
        .descriptorSetCount = 1,
        .pSetLayouts = &State.BindlessLayout,
    };
    if (vkAllocateDescriptorSets(State.LogicalDevice, &SetInfo, &State.BindlessSet) != VK_SUCCESS) {
        return core::Fail(core::ErrorCode::DeviceLost, "vkAllocateDescriptorSets failed");
    }
    return {};
}

[[nodiscard]] core::Result<void> CreateWindowSurface(
    [[maybe_unused]] DeviceImplState& State,
    [[maybe_unused]] const DeviceConfig& Config
) {
#if !defined(PLANA_HEADLESS_ONLY)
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

// Leaves what it made in State also when a step fails.
[[nodiscard]] core::Result<void> CreateAll(DeviceImplState& State) {
    const DeviceConfig& Config = State.Config;
    if (volkInitialize() != VK_SUCCESS) {
        return core::Fail(core::ErrorCode::Unsupported, "volkInitialize failed (no Vulkan loader found on system)");
    }
    if (core::Result<void> Created = CreateInstance(State, Config); !Created) {
        return Created;
    }
    if (Config.EnableSwapchain) {
        if (core::Result<void> Created = CreateWindowSurface(State, Config); !Created) {
            return Created;
        }
    }
    if (core::Result<void> Picked = PickPhysicalDevice(State, Config); !Picked) {
        return Picked;
    }
    const AdapterLimits Limits = ReadAdapterProperties(State);
    if (core::Result<void> Created = CreateLogicalDevice(State, Config, Limits); !Created) {
        return Created;
    }
    if (core::Result<void> Created = CreateAllocator(State); !Created) {
        return Created;
    }
    if (core::Result<void> Created = CreateCommandAndSyncObjects(State); !Created) {
        return Created;
    }
    SetBindlessCapacities(State, Limits);
    if (core::Result<void> Created = CreateBindlessDescriptors(State); !Created) {
        return Created;
    }
    if (Config.EnableSwapchain &&
        !CreateOrRecreateSwapchain(
            State,
            Config.TargetPlatform->GetWindowWidth(),
            Config.TargetPlatform->GetWindowHeight()
        )) {
        return core::Fail(core::ErrorCode::DeviceLost, "CreateOrRecreateSwapchain failed");
    }
    return {};
}

// Vulkan ignores a destroy call for a null handle, so this also cleans up after a CreateAll that failed half way.
void DestroyLogicalDevice(DeviceImplState& State) {
    VkDevice LogicalDevice = State.LogicalDevice;
    vkDeviceWaitIdle(LogicalDevice);

    DestroyRetiredUpTo(State, UINT64_MAX);
    const auto DestroyAll = [&State](auto& Table) {
        for (auto& Object : Table.TakeAll()) {
            DestroyObject(State, std::move(Object));
        }
    };
    DestroyAll(State.AccelerationStructures);
    DestroyAll(State.ComputePipelines);
    DestroyAll(State.GraphicsPipelines);
    DestroyAll(State.Shaders);
    DestroyAll(State.Samplers);
    DestroyAll(State.Textures);
    DestroyAll(State.Buffers);

    DestroySwapchain(State);
    vkDestroyDescriptorPool(LogicalDevice, State.BindlessPool, nullptr);
    vkDestroyDescriptorSetLayout(LogicalDevice, State.BindlessLayout, nullptr);
    for (const FrameSyncSlot& Frame : State.Frames) {
        vkDestroyQueryPool(LogicalDevice, Frame.TimestampPool, nullptr);
        vkDestroySemaphore(LogicalDevice, Frame.ImageAvailableSemaphore, nullptr);
        vkDestroyFence(LogicalDevice, Frame.InFlightFence, nullptr);
        vkDestroyCommandPool(LogicalDevice, Frame.CommandPool, nullptr);
    }
    vkDestroySemaphore(LogicalDevice, State.TimelineSemaphore, nullptr);
    vkDestroyFence(LogicalDevice, State.ImmediateFence, nullptr);
    vkDestroyCommandPool(LogicalDevice, State.ImmediatePool, nullptr);
    vmaDestroyAllocator(State.Allocator);
    vkDestroyDevice(LogicalDevice, nullptr);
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
    ResetValidationStats();
    if (Config.EnableValidation) {
        ConfigureValidationLayerSearchPath();
    }
    if (core::Result<void> Created = CreateAll(*Impl); !Created) {
        Shutdown();
        return Created;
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
    if (Impl->LogicalDevice != VK_NULL_HANDLE) {
        DestroyLogicalDevice(*Impl);
    }
    if (Impl->Surface != VK_NULL_HANDLE) {
        vkDestroySurfaceKHR(Impl->Instance, Impl->Surface, nullptr);
    }
    if (Impl->DebugMessenger != VK_NULL_HANDLE) {
        vkDestroyDebugUtilsMessengerEXT(Impl->Instance, Impl->DebugMessenger, nullptr);
    }
    if (Impl->Instance != VK_NULL_HANDLE) {
        vkDestroyInstance(Impl->Instance, nullptr);
    }
    // What validation reported stays readable, also what it reported about this shutdown.
    const ValidationStats Reported = GetValidationStats();
    Impl = std::make_unique<ImplState>();
    Impl->Validation = Reported;
}

bool Device::IsInitialized() const noexcept {
    return Impl->Initialized;
}

bool Device::IsValidationEnabled() const noexcept {
    return Impl->ValidationEnabled;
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
        {"swapchain_format", core::EnumName(Impl->SwapchainFormat)},
        {"completed_timeline_value", GetCompletedTimelineValue()},
        {"bindless_registered_textures", Impl->BindlessTextures.Registered.size()},
        {"bindless_free_texture_slots", Impl->BindlessTextures.FreeIndices.size()},
        {"bindless_registered_buffers", Impl->BindlessBuffers.Registered.size()},
        {"bindless_free_buffer_slots", Impl->BindlessBuffers.FreeIndices.size()},
        {"bindless_registered_cubemaps", Impl->BindlessCubemaps.Registered.size()},
        {"bindless_registered_shadow_arrays", Impl->BindlessShadowArrays.Registered.size()},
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
