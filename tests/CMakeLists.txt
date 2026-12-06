include(Catch)

# Stand-in for the Claude Code CLI used by agent/TestAiChat.cpp (no Claude login on CI).
add_executable(plana_test_fake_acp_agent support/FakeAcpAgent.cpp)
target_link_libraries(plana_test_fake_acp_agent PRIVATE plana::compiler_options nlohmann_json::nlohmann_json)

# Crashes on purpose for platform/TestCrashHandler.cpp.
add_executable(plana_test_crash_probe support/CrashProbe.cpp)
target_link_libraries(plana_test_crash_probe PRIVATE plana::compiler_options plana::core plana::platform)

add_executable(plana_tests
    support/TestGpu.cpp
    core/TestCoreFoundation.cpp
    core/TestCoreReflection.cpp
    core/TestFramePacer.cpp
    core/TestGroundMotion.cpp
    core/TestJobSystem.cpp
    core/TestSharedHelpers.cpp
    core/TestUnitSuffixes.cpp
    asset/TestAssetAndCooker.cpp
    asset/TestBuiltinPrimitives.cpp
    rhi/TestRhiAndRender.cpp
    rhi/TestRhiFeatures.cpp
    render/TestBloomDiffusion.cpp
    render/TestCharacterRender.cpp
    render/TestGpuStructLayout.cpp
    render/TestHumanoidRender.cpp
    render/TestLightClusters.cpp
    render/TestLocalLights.cpp
    render/TestLocalShadows.cpp
    render/TestLookDevScenes.cpp
    render/TestMotionBlur.cpp
    render/TestMotionHistory.cpp
    render/TestOcclusionCulling.cpp
    render/TestParticles.cpp
    render/TestPbrAndRender.cpp
    render/TestReflectionProbes.cpp
    render/TestShaderHotReload.cpp
    render/TestShaderInterop.cpp
    render/TestStageLighting.cpp
    render/TestStageTimeline.cpp
    render/TestVisualizationModes.cpp
    render/TestVolumetrics.cpp
    world/TestCanonicalJson.cpp
    world/TestLightUnits.cpp
    world/TestProfileTuningStore.cpp
    world/TestSystemScheduler.cpp
    world/TestWorldEcsAndScene.cpp
    physics/TestCharacterAndVehiclePhysics.cpp
    physics/TestPhysicsJolt.cpp
    physics/TestRagdollAndHumanoidIk.cpp
    anim/TestAnimationRetargetAndGraph.cpp
    anim/TestInputActionAndAnimation.cpp
    anim/TestLocomotionQuality.cpp
    anim/TestMotionMatching.cpp
    anim/TestSpringBone.cpp
    anim/TestTurnAround.cpp
    audio/TestAudioEngine.cpp
    audio/TestAudioPacing.cpp
    audio/TestPaudio.cpp
    runtime/TestAudioRuntime.cpp
    runtime/TestCaptureDeterminism.cpp
    runtime/TestCaptureMetadata.cpp
    runtime/TestInputReplay.cpp
    runtime/TestRuntimeAndCli.cpp
    runtime/TestSimulationStep.cpp
    runtime/TestSystemOrderShuffle.cpp
    runtime/TestTimeline.cpp
    agent/TestAgentIpcAndMcp.cpp
    agent/TestAiChat.cpp
    cli/TestMovieWriter.cpp
    cooker/TestHumanoidAndVrmCooker.cpp
    cooker/TestMmdRig.cpp
    cooker/TestSourceConventions.cpp
    cooker/TestVmdCooker.cpp
    devtools/TestDevToolsOverlay.cpp
    games/TestGameProjects.cpp
    games/third_person_sample/TestMotionQuality.cpp
    games/third_person_sample/TestMotionReviewMovies.cpp
    games/third_person_sample/TestThirdPersonSample.cpp
    games/third_person_sample/TestThirdPersonSlopes.cpp
    games/third_person_sample/TestThirdPersonStations.cpp
    games/first_person_sample/TestFirstPersonSample.cpp
    platform/TestCrashHandler.cpp
)
plana_add_windows_exe_resources(plana_tests)

# Shared test helpers live in support/ and are included by bare name (#include "TestGpu.h").
# render/TestGpuStructLayout.cpp reads the renderer's private GPU struct mirrors (RendererGpuTypes.h).
target_include_directories(plana_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/support" "${CMAKE_SOURCE_DIR}/engine/render/src")

target_compile_definitions(plana_tests
    PRIVATE
        PLANA_TEST_GOLDEN_DIR="${CMAKE_CURRENT_SOURCE_DIR}/golden"
        PLANA_TEST_CONTENT_DIR="${CMAKE_SOURCE_DIR}/content"
        PLANA_TEST_SCENE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/scenes"
        PLANA_TEST_MOTION_BASELINE_PATH="${CMAKE_CURRENT_SOURCE_DIR}/games/third_person_sample/motion_quality_baseline.json"
        PLANA_TEST_STAGED_CONTENT_DIR="${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/content"
        PLANA_TEST_FAKE_ACP_AGENT_PATH="$<TARGET_FILE:plana_test_fake_acp_agent>"
        PLANA_TEST_CRASH_PROBE_PATH="$<TARGET_FILE:plana_test_crash_probe>"
        $<$<BOOL:${PLANA_BUILD_COOKER}>:PLANA_HAS_COOKER=1>
)

target_link_libraries(plana_tests
    PRIVATE
        plana::compiler_options
        Catch2::Catch2WithMain
        plana::core
        plana::platform
        plana::asset
        plana::rhi
        plana::render
        plana::world
        plana::physics
        plana::anim
        plana::audio
        plana::gameplay
        plana::runtime
        plana::agent
        plana::cli_lib
        plana::games::third_person_sample
        plana::games::first_person_sample
        $<$<BOOL:${PLANA_BUILD_COOKER}>:plana::cooker_lib>
        $<$<NOT:$<BOOL:${PLANA_HEADLESS_ONLY}>>:plana::devtools>
)

add_dependencies(plana_tests plana_test_fake_acp_agent plana_test_crash_probe)

if(TARGET plana_cook_default_assets)
    add_dependencies(plana_tests plana_cook_default_assets)
endif()

# CTest may run tests in parallel (CI sets CTEST_PARALLEL_LEVEL). Wall-clock timing tests, tagged [perf], run alone
# so other processes cannot stall their measured frames.
catch_discover_tests(plana_tests TEST_SPEC "~[perf]")
catch_discover_tests(plana_tests TEST_SPEC "[perf]" PROPERTIES RUN_SERIAL TRUE)

add_test(
    NAME plana_cli_headless_10_frames
    COMMAND plana_cli --headless --frames 10 --inspect
)

# PMX reader / converter round trip on a procedural model, and the text .x stage converter (scripts are Python,
# standard library only). -B keeps the run from leaving __pycache__ next to the scripts.
find_package(Python3 COMPONENTS Interpreter QUIET)
if(Python3_Interpreter_FOUND)
    # Every script test runs with a Korean Windows console encoding (cp949) on all platforms, so a script that prints
    # Japanese MMD names it cannot encode fails here instead of only on a Korean Windows PC.
    function(plana_add_script_test TEST_NAME SCRIPT_FILE)
        add_test(
            NAME ${TEST_NAME}
            COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/scripts/${SCRIPT_FILE}"
        )
        set_tests_properties(${TEST_NAME} PROPERTIES ENVIRONMENT "PYTHONIOENCODING=cp949;PYTHONUTF8=0")
    endfunction()
    plana_add_script_test(plana_pmx_converter_test test_pmx_converter.py)
    plana_add_script_test(plana_lookdev_scripts_test test_lookdev_scripts.py)
    plana_add_script_test(plana_clean_build_test test_clean_build.py)
    plana_add_script_test(plana_capture_info_test test_capture_info.py)
    plana_add_script_test(plana_encode_movie_test test_encode_movie.py)
    plana_add_script_test(plana_x_converter_test test_x_converter.py)
    plana_add_script_test(plana_launcher_projects_test test_launcher_projects.py)
    plana_add_script_test(plana_migrate_scenes_test test_migrate_scenes.py)
    plana_add_script_test(plana_retarget_clips_test test_retarget_humanoid_clips.py)
    plana_add_script_test(plana_gait_clips_test test_author_gait_clips.py)
    plana_add_script_test(plana_quality_trend_test test_quality_trend.py)
    plana_add_script_test(plana_python_names_test test_check_python_names.py)
else()
    message(WARNING "Python 3 not found; plana_pmx_converter_test, plana_lookdev_scripts_test, plana_clean_build_test, plana_capture_info_test, plana_encode_movie_test, plana_x_converter_test, plana_launcher_projects_test, plana_migrate_scenes_test, plana_retarget_clips_test, plana_gait_clips_test, plana_quality_trend_test and plana_python_names_test are not registered.")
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
