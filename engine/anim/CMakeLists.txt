add_compile_definitions(PLANA_LOG_CATEGORY=Animation)
add_library(plana_anim STATIC
    src/AnimationComponents.cpp
    src/AnimationGraph.cpp
    src/AnimationEngine.cpp
    src/AnimationSystems.cpp
    src/AnimationTuning.cpp
    src/ClipChannels.cpp
    src/HumanoidRetargeter.cpp
    src/FootPlacement.cpp
    src/Inertialization.cpp
    src/LocomotionAdjustment.cpp
    src/LocomotionPose.cpp
    src/MmdRigSolver.cpp
    src/MotionMatching.cpp
    src/PoseAdjustment.cpp
    src/PoseEvaluation.cpp
    src/PoseSampling.cpp
    src/SkeletonDebugDraw.cpp
    src/SpringBoneSolver.cpp
    src/TurnAround.cpp
    src/TwoBoneIk.cpp
)
add_library(plana::anim ALIAS plana_anim)
# Per-tick pose, IK and SpringBone math over every joint: one MMD character must keep 60 Hz in Debug.
plana_optimize_in_debug(plana_anim)

target_include_directories(plana_anim
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(plana_anim
    PUBLIC
        plana::core
        plana::platform
        plana::asset
        plana::world
    PRIVATE
        plana::compiler_options
)
