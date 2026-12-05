include(Catch)

# Stand-in for the Claude Code CLI used by TestAiChat.cpp (no Claude login on CI).
add_executable(plana_test_fake_acp_agent FakeAcpAgent.cpp)
target_link_libraries(plana_test_fake_acp_agent PRIVATE plana::compiler_options nlohmann_json::nlohmann_json)

# Crashes on purpose for TestCrashHandler.cpp.
add_executable(plana_test_crash_probe CrashProbe.cpp)
target_link_libraries(plana_test_crash_probe PRIVATE plana::compiler_options plana::core plana::platform)

add_executable(plana_tests
    TestAgentIpcAndMcp.cpp
    TestAiChat.cpp
    TestAnimationRetargetAndGraph.cpp
    TestAssetAndCooker.cpp
    TestAudioEngine.cpp
    TestAudioPacing.cpp
    TestAudioRuntime.cpp
    TestBuiltinPrimitives.cpp
    TestTimeline.cpp
    TestStageTimeline.cpp
    TestPaudio.cpp
    TestCanonicalJson.cpp
    TestGroundMotion.cpp
    TestCaptureDeterminism.cpp
    TestCaptureMetadata.cpp
    TestMovieWriter.cpp
    TestMotionReviewMovies.cpp
    TestVisualizationModes.cpp
    TestCoreFoundation.cpp
    TestCrashHandler.cpp
    TestCoreReflection.cpp
    TestFramePacer.cpp
    TestDevToolsOverlay.cpp
    TestGameProjects.cpp
    TestGpu.cpp
    TestGpuStructLayout.cpp
    TestHumanoidAndVrmCooker.cpp
    TestVmdCooker.cpp
    TestHumanoidRender.cpp
    TestInputActionAndAnimation.cpp
    TestJobSystem.cpp
    TestLightClusters.cpp
    TestLightUnits.cpp
    TestLocalLights.cpp
    TestLocalShadows.cpp
    TestLocomotionQuality.cpp
    TestLookDevScenes.cpp
    TestVolumetrics.cpp
    TestStageLighting.cpp
    TestMmdRig.cpp
    TestBloomDiffusion.cpp
    TestMotionBlur.cpp
    TestMotionHistory.cpp
    TestMotionMatching.cpp
    TestMotionQuality.cpp
    TestOcclusionCulling.cpp
    TestParticles.cpp
    TestPbrAndRender.cpp
    TestPhysicsJolt.cpp
    TestReflectionProbes.cpp
    TestProfileTuningStore.cpp
    TestRagdollAndHumanoidIk.cpp
    TestRhiAndRender.cpp
    TestRhiFeatures.cpp
    TestRuntimeAndCli.cpp
    TestSimulationStep.cpp
    TestShaderHotReload.cpp
    TestShaderInterop.cpp
    TestSharedHelpers.cpp
    TestSpringBone.cpp
    TestSourceConventions.cpp
    TestSystemOrderShuffle.cpp
    TestSystemScheduler.cpp
    TestTurnAround.cpp
    TestUnitSuffixes.cpp
    TestCharacterRender.cpp
    TestCharacterAndVehiclePhysics.cpp
    TestThirdPersonSample.cpp
    TestThirdPersonSlopes.cpp
    TestThirdPersonStations.cpp
    TestFirstPersonSample.cpp
    TestWorldEcsAndScene.cpp
)
plana_add_windows_exe_resources(plana_tests)

# TestGpuStructLayout.cpp reads the renderer's private GPU struct mirrors (RendererGpuTypes.h).
target_include_directories(plana_tests PRIVATE "${CMAKE_SOURCE_DIR}/engine/render/src")

target_compile_definitions(plana_tests
    PRIVATE
        PLANA_TEST_GOLDEN_DIR="${CMAKE_CURRENT_SOURCE_DIR}/golden"
        PLANA_TEST_CONTENT_DIR="${CMAKE_SOURCE_DIR}/content"
        PLANA_TEST_SCENE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/scenes"
        PLANA_TEST_MOTION_BASELINE_PATH="${CMAKE_CURRENT_SOURCE_DIR}/motion_quality_baseline.json"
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
    add_test(
        NAME plana_pmx_converter_test
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/scripts/test_pmx_converter.py"
    )
    add_test(
        NAME plana_lookdev_scripts_test
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/scripts/test_lookdev_scripts.py"
    )
    add_test(
        NAME plana_clean_build_test
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/scripts/test_clean_build.py"
    )
    add_test(
        NAME plana_capture_info_test
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/scripts/test_capture_info.py"
    )
    add_test(
        NAME plana_encode_movie_test
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/scripts/test_encode_movie.py"
    )
    add_test(
        NAME plana_x_converter_test
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/scripts/test_x_converter.py"
    )
    add_test(
        NAME plana_launcher_projects_test
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/scripts/test_launcher_projects.py"
    )
    add_test(
        NAME plana_migrate_scenes_test
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/scripts/test_migrate_scenes.py"
    )
    add_test(
        NAME plana_retarget_clips_test
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/scripts/test_retarget_humanoid_clips.py"
    )
    add_test(
        NAME plana_gait_clips_test
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/scripts/test_author_gait_clips.py"
    )
    add_test(
        NAME plana_quality_trend_test
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/scripts/test_quality_trend.py"
    )
else()
    message(WARNING "Python 3 not found; plana_pmx_converter_test, plana_lookdev_scripts_test, plana_clean_build_test, plana_capture_info_test, plana_encode_movie_test, plana_x_converter_test, plana_launcher_projects_test, plana_migrate_scenes_test, plana_retarget_clips_test, plana_gait_clips_test and plana_quality_trend_test are not registered.")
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
