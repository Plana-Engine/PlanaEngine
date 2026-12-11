include(Catch)

# Stand-in for the Claude Code CLI used by agent/TestAiChat.cpp (no Claude login on CI).
add_executable(plana_test_fake_acp_agent support/FakeAcpAgent.cpp)
target_link_libraries(plana_test_fake_acp_agent PRIVATE plana::compiler_options plana::core)

# Crashes on purpose for platform/TestCrashHandler.cpp.
add_executable(plana_test_crash_probe support/CrashProbe.cpp)
target_link_libraries(plana_test_crash_probe PRIVATE plana::compiler_options plana::core plana::platform)

# The test sources compile in an object library and plana_tests only links them. plana_tests waits for the helper
# programs and the cooked assets (add_dependencies below), and a target-level dependency makes Ninja build it before
# every source of the target: on plana_tests itself, compiling one test file would first build the whole engine, the
# CLI and the cooker. The CI clang-tidy jobs build one third of the objects each and rely on that not happening.
add_library(plana_tests_objects OBJECT
    support/TestGpu.cpp
    core/TestAxisConvention.cpp
    core/TestCoreFoundation.cpp
    core/TestCoreReflection.cpp
    core/TestFieldCodecErrors.cpp
    core/TestFramePacer.cpp
    core/TestGroundMotion.cpp
    core/TestJobSystem.cpp
    core/TestJsonObjectReader.cpp
    core/TestJson.cpp
    core/TestByteIo.cpp
    core/TestResult.cpp
    core/TestSharedHelpers.cpp
    core/TestUnitSuffixes.cpp
    core/TestUiDrawList.cpp
    asset/TestAsset.cpp
    asset/TestBuiltinPrimitives.cpp
    rhi/TestRhi.cpp
    render/TestBloomDiffusion.cpp
    render/TestCameraRay.cpp
    render/TestCharacterRender.cpp
    render/TestGoldenImage.cpp
    render/TestGpuStructLayout.cpp
    render/TestHumanoidRender.cpp
    render/TestLightClusters.cpp
    render/TestLocalLights.cpp
    render/TestLocalShadows.cpp
    render/TestLookDevScenes.cpp
    render/TestMeshLod.cpp
    render/TestMotionBlur.cpp
    render/TestMotionHistory.cpp
    render/TestOcclusionCulling.cpp
    render/TestParticles.cpp
    render/TestPbrAndRender.cpp
    render/TestReflectionProbes.cpp
    render/TestRenderGraph.cpp
    render/TestScreenReflections.cpp
    render/TestShaderHotReload.cpp
    render/TestShaderInterop.cpp
    render/TestStageLighting.cpp
    render/TestStageTimeline.cpp
    render/TestUiDrawListRender.cpp
    render/TestVisualizationModes.cpp
    render/TestVolumetrics.cpp
    world/TestCanonicalJson.cpp
    world/TestLightUnits.cpp
    world/TestPrefab.cpp
    world/TestPrefabAuthoring.cpp
    world/TestPrefabHotReload.cpp
    world/TestPrefabScene.cpp
    world/TestPrefabListing.cpp
    world/TestProfileTuningStore.cpp
    world/TestSceneSerializer.cpp
    world/TestSystemScheduler.cpp
    world/TestSystemWorld.cpp
    world/TestTransformHierarchy.cpp
    world/TestComponentJsonEdits.cpp
    world/TestVisibility.cpp
    world/TestWorldEcsAndScene.cpp
    physics/TestCharacterMoveInput.cpp
    physics/TestCharacterPhysics.cpp
    physics/TestContactSides.cpp
    physics/TestPhysicsJolt.cpp
    physics/TestHumanoidIk.cpp
    physics/TestKinematicBody.cpp
    physics/TestRagdoll.cpp
    physics/TestSurfaceMaterialFiles.cpp
    gameplay/TestCameraRig.cpp
    gameplay/TestGameModuleGuardrails.cpp
    gameplay/TestGameResources.cpp
    gameplay/TestGameState.cpp
    gameplay/TestInteraction.cpp
    gameplay/TestKinematicMover.cpp
    anim/TestAnimationPlayers.cpp
    anim/TestAnimationRetargetAndGraph.cpp
    anim/TestInputActionAndAnimation.cpp
    anim/TestLocomotionQuality.cpp
    anim/TestMotionMatching.cpp
    anim/TestSpringBone.cpp
    anim/TestSkinnedMeshRuntime.cpp
    anim/TestTurnAround.cpp
    anim/TestTuningStoreErrors.cpp
    audio/TestAudioEngine.cpp
    audio/TestAudioPacing.cpp
    audio/TestPaudio.cpp
    runtime/TestAudioRuntime.cpp
    runtime/TestCaptureDeterminism.cpp
    runtime/TestCaptureMetadata.cpp
    runtime/TestInputReplay.cpp
    runtime/TestMeshComponents.cpp
    runtime/TestRenderInterpolation.cpp
    runtime/TestRuntimeAndCli.cpp
    runtime/TestRuntimeSceneFiles.cpp
    runtime/TestSceneAssetRelease.cpp
    runtime/TestSimulationStep.cpp
    runtime/TestSystemOrderShuffle.cpp
    runtime/TestEngineSystemRegistration.cpp
    runtime/TestTickBudget.cpp
    runtime/TestTimeline.cpp
    runtime/TestTwoRuntimes.cpp
    runtime/TestWriteOwnerAudit.cpp
    agent/TestAgentGameplay.cpp
    agent/TestAgentPrefab.cpp
    agent/TestAgentToolErrors.cpp
    agent/TestAgentIpcAndMcp.cpp
    agent/TestAgentParams.cpp
    agent/TestAiChat.cpp
    agent/TestMaterialOverrides.cpp
    cli/TestMovieWriter.cpp
    launch/TestLaunchOptions.cpp
    cooker/TestCookSidecar.cpp
    cooker/TestCooker.cpp
    cooker/TestCookerErrors.cpp
    cooker/TestHumanoidAndVrmCooker.cpp
    cooker/TestMmdRig.cpp
    cooker/TestSourceConventions.cpp
    cooker/TestVmdCooker.cpp
    cooker/TestVrmMetadata.cpp
    devtools/TestDevToolsOverlay.cpp
    games/TestGamePrefabs.cpp
    games/TestGameProjects.cpp
    games/TestSampleGoldens.cpp
    games/third_person_sample/TestLocomotionDebugDraw.cpp
    games/third_person_sample/TestMotionQuality.cpp
    games/third_person_sample/TestMotionReviewMovies.cpp
    games/third_person_sample/TestMotionVariants.cpp
    games/third_person_sample/TestThirdPersonSample.cpp
    games/third_person_sample/TestThirdPersonSlopes.cpp
    games/third_person_sample/TestThirdPersonStairs.cpp
    games/third_person_sample/TestThirdPersonStations.cpp
    games/first_person_sample/TestFirstPersonSample.cpp
    platform/TestCrashHandler.cpp
    platform/TestProcess.cpp
    platform/TestInputBindingsFile.cpp
    ui/TestUiLayout.cpp
    ui/TestUiPerf.cpp
    ui/TestUiRender.cpp
)

add_executable(plana_tests)
target_link_libraries(plana_tests PRIVATE plana_tests_objects)
plana_add_windows_exe_resources(plana_tests)

# Shared test helpers live in support/ and are included by bare name (#include "TestGpu.h").
# render/TestGpuStructLayout.cpp reads the renderer's private GPU struct mirrors (RendererGpuTypes.h), and
# agent/TestAgentParams.cpp the agent tools' param reader (AgentToolParams.h).
# engine/<module>/src for anim, physics, gameplay and runtime: their <Module>WriteKey.h, so tests can set engine runtime
# state directly (AGENTS.md rule `write-owner`).
target_include_directories(plana_tests_objects PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/support"
    "${CMAKE_SOURCE_DIR}/engine/render/src"
    "${CMAKE_SOURCE_DIR}/engine/agent/src"
    "${CMAKE_SOURCE_DIR}/engine/anim/src"
    "${CMAKE_SOURCE_DIR}/engine/physics/src"
    "${CMAKE_SOURCE_DIR}/engine/gameplay/src"
    "${CMAKE_SOURCE_DIR}/engine/runtime/src"
)

target_compile_definitions(plana_tests_objects
    PRIVATE
        PLANA_TEST_GOLDEN_DIR="${CMAKE_CURRENT_SOURCE_DIR}/golden"
        PLANA_TEST_CONTENT_DIR="${CMAKE_SOURCE_DIR}/content"
        PLANA_TEST_SCENE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/scenes"
        PLANA_TEST_MOTION_VARIANT_DIR="${CMAKE_CURRENT_SOURCE_DIR}/games/third_person_sample/motion_variants"
        PLANA_TEST_STAGED_CONTENT_DIR="${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/content"
        PLANA_TEST_FAKE_ACP_AGENT_PATH="$<TARGET_FILE:plana_test_fake_acp_agent>"
        PLANA_TEST_CRASH_PROBE_PATH="$<TARGET_FILE:plana_test_crash_probe>"
        PLANA_TEST_CLI_PATH="$<TARGET_FILE:plana_cli>"
        $<$<BOOL:${PLANA_BUILD_COOKER}>:PLANA_HAS_COOKER=1>
)

# PUBLIC: plana_tests links what its objects use.
target_link_libraries(plana_tests_objects
    PUBLIC
        plana::compiler_options
        Catch2::Catch2WithMain
        plana::core
        plana::platform
        plana::asset
        plana::rhi
        plana::render
        plana::world
        plana::particles
        plana::physics
        plana::anim
        plana::audio
        plana::ui
        plana::gameplay
        plana::runtime
        plana::launch
        plana::agent
        plana::cli_lib
        plana::games::third_person_sample
        plana::games::first_person_sample
        $<$<BOOL:${PLANA_BUILD_COOKER}>:plana::cooker_lib>
        $<$<NOT:$<BOOL:${PLANA_HEADLESS_ONLY}>>:plana::devtools>
)

add_dependencies(plana_tests plana_test_fake_acp_agent plana_test_crash_probe plana_cli)

if(TARGET plana_cook_default_assets)
    add_dependencies(plana_tests plana_cook_default_assets)
endif()

# CTest may run tests in parallel (CI sets CTEST_PARALLEL_LEVEL). Wall-clock timing tests, tagged [perf], run alone
# so other processes cannot stall their measured frames.
# Each test's Catch2 tags are its CTest labels (scripts/pre_pr_check.ps1 runs the changed modules' tests by label).
catch_discover_tests(plana_tests TEST_SPEC "~[perf]" ADD_TAGS_AS_LABELS)
catch_discover_tests(plana_tests TEST_SPEC "[perf]" ADD_TAGS_AS_LABELS PROPERTIES RUN_SERIAL TRUE)

add_test(
    NAME plana_cli_headless_10_frames
    COMMAND plana_cli --frames 10 --inspect
)

# Python script tests (standard library only). -B keeps the run from leaving __pycache__ next to the scripts.
find_package(Python3 COMPONENTS Interpreter QUIET)
if(Python3_Interpreter_FOUND)
    # Every script test runs with a Korean Windows console encoding (cp949) on all platforms, so a script that prints
    # Japanese MMD names it cannot encode fails here instead of only on a Korean Windows PC.
    # Every tests/scripts/test_<name>.py is registered as CTest plana_<name>_test; adding a file is enough.
    file(GLOB PLANA_SCRIPT_TESTS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/scripts/test_*.py")
    foreach(SCRIPT_PATH IN LISTS PLANA_SCRIPT_TESTS)
        get_filename_component(SCRIPT_NAME "${SCRIPT_PATH}" NAME_WE)
        string(REGEX REPLACE "^test_" "" SCRIPT_NAME "${SCRIPT_NAME}")
        add_test(NAME plana_${SCRIPT_NAME}_test COMMAND "${Python3_EXECUTABLE}" -B "${SCRIPT_PATH}")
        set_tests_properties(plana_${SCRIPT_NAME}_test PROPERTIES ENVIRONMENT "PYTHONIOENCODING=cp949;PYTHONUTF8=0")
    endforeach()
else()
    message(WARNING "Python 3 not found; the tests/scripts/test_*.py tests are not registered.")
endif()

# License guard (AGENTS.md rule `local-only-content`), independent of PLANA_ENFORCE_STYLE.
add_test(
    NAME plana_local_content_check
    COMMAND "${CMAKE_COMMAND}" "-DSOURCE_ROOT=${CMAKE_SOURCE_DIR}" -P "${CMAKE_SOURCE_DIR}/cmake/CheckLocalContentRefs.cmake"
)

# Content root rules (AGENTS.md rule `game-projects`): no engine/game shadowing, no game:// or required_game_module in
# engine content, prefixed paths.
add_test(
    NAME plana_content_paths_check
    COMMAND "${CMAKE_COMMAND}" "-DSOURCE_ROOT=${CMAKE_SOURCE_DIR}" -P "${CMAKE_SOURCE_DIR}/cmake/CheckContentPaths.cmake"
)

# App icon (cmake/windows/plana.ico): every size Windows shows unscaled is present.
add_test(
    NAME plana_app_icon_check
    COMMAND "${CMAKE_COMMAND}" "-DSOURCE_ROOT=${CMAKE_SOURCE_DIR}" -P "${CMAKE_SOURCE_DIR}/cmake/CheckAppIcon.cmake"
)

if(PLANA_ENFORCE_STYLE)
    add_test(
        NAME plana_coding_style_check
        COMMAND "${CMAKE_COMMAND}"
            "-DSOURCE_ROOT=${CMAKE_SOURCE_DIR}"
            "-DCLANG_FORMAT_EXE=${PLANA_CLANG_FORMAT_EXE}"
            "-DCLANG_FORMAT_REQUIRED_MAJOR=${PLANA_CLANG_FORMAT_REQUIRED_MAJOR}"
            -P "${CMAKE_SOURCE_DIR}/cmake/CheckStyle.cmake"
    )
endif()

# Repository paths named in Markdown documents exist (AGENTS.md rule `doc-paths-exist`).
add_test(
    NAME plana_doc_paths_check
    COMMAND "${CMAKE_COMMAND}" "-DSOURCE_ROOT=${CMAKE_SOURCE_DIR}" -P "${CMAKE_SOURCE_DIR}/cmake/CheckDocPaths.cmake"
)

# Architecture rules (AGENTS.md rules `names`, `header-isolation`, `interface-only-inheritance`), independent of
# PLANA_ENFORCE_STYLE.
add_test(
    NAME plana_architecture_check
    COMMAND "${CMAKE_COMMAND}" "-DSOURCE_ROOT=${CMAKE_SOURCE_DIR}" -P "${CMAKE_SOURCE_DIR}/cmake/CheckArchitecture.cmake"
)
