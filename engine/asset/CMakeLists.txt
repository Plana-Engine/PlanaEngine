add_compile_definitions(PLANA_LOG_CATEGORY=Asset)
add_library(plana_asset STATIC
    src/AssetFormat.cpp
    src/AssetManager.cpp
    src/AssetManifest.cpp
    src/BuiltinPrimitives.cpp
    src/CookedAssetReaders.cpp
    src/HumanoidAvatarJson.cpp
    src/HumanoidRigNames.cpp
    src/HumanoidTypes.cpp
    src/MaterialRule.cpp
    src/MeshGeometry.cpp
    src/MmdRig.cpp
    src/SeaShoreMap.cpp
    src/Terrain.cpp
    src/WaterFlowMap.cpp
)
add_library(plana::asset ALIAS plana_asset)

target_include_directories(plana_asset
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(plana_asset
    PUBLIC
        plana::core
        plana::platform
)
