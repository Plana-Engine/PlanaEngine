add_compile_definitions(PLANA_LOG_CATEGORY=Rhi)
add_library(plana_rhi STATIC
    src/AccelerationStructures.cpp
    src/CommandList.cpp
    src/Device.cpp
    src/DeviceBindless.cpp
    src/DeviceDeferredDeletion.cpp
    src/DeviceFormats.cpp
    src/DeviceFrame.cpp
    src/DevicePipelines.cpp
    src/DeviceResources.cpp
    src/DeviceSwapchain.cpp
    src/GraphicsSupport.cpp
    src/ValidationLayerDirectory.cpp
    src/VmaUsage.cpp
)
add_library(plana::rhi ALIAS plana_rhi)

target_include_directories(plana_rhi
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(plana_rhi
    PUBLIC
        plana::core
    PRIVATE
        plana::platform
        Vulkan::Headers
        volk::volk_headers
        GPUOpen::VulkanMemoryAllocator
)
if(NOT PLANA_SHIPPING)
    target_sources(plana_rhi PRIVATE src/ShaderCache.cpp src/ShaderCompiler.cpp)
    target_link_libraries(plana_rhi PRIVATE slang::slang)
endif()

if(NOT PLANA_HEADLESS_ONLY)
    target_link_libraries(plana_rhi
        PRIVATE
            SDL3::SDL3
    )
endif()

if(DEFINED PLANA_VCPKG_VALIDATION_LAYER_DIR AND NOT "${PLANA_VCPKG_VALIDATION_LAYER_DIR}" STREQUAL "")
    set_source_files_properties(src/ValidationLayerDirectory.cpp PROPERTIES
        COMPILE_DEFINITIONS "PLANA_VCPKG_VALIDATION_LAYER_DIR=\"${PLANA_VCPKG_VALIDATION_LAYER_DIR}\""
    )
endif()
