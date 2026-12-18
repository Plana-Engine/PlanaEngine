add_compile_definitions(PLANA_LOG_CATEGORY=Test)
include(Catch)

add_executable(plana_test_fake_acp_agent support/FakeAcpAgent.cpp)
target_link_libraries(plana_test_fake_acp_agent PRIVATE plana::compiler_options plana::core)

add_executable(plana_test_crash_probe support/CrashProbe.cpp)
target_link_libraries(plana_test_crash_probe PRIVATE plana::compiler_options plana::core plana::platform)
plana_enable_exceptions(plana_test_crash_probe)

# The test sources compile in an object library and plana_tests only links them. plana_tests waits for the helper
# programs and the cooked assets (add_dependencies below), and a target-level dependency makes Ninja build it before
# every source of the target: on plana_tests itself, compiling one test file would first build the whole engine, the
# CLI and the cooker. The CI clang-tidy jobs build one third of the objects each and rely on that not happening.
# Every Test*.cpp under tests/ (support/TestGpu.cpp included) is a test source: a new file joins on the next build.
file(GLOB_RECURSE PLANA_TEST_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/Test*.cpp")
add_library(plana_tests_objects OBJECT ${PLANA_TEST_SOURCES})
plana_enable_exceptions(plana_tests_objects)

add_executable(plana_tests)
target_link_libraries(plana_tests PRIVATE plana_tests_objects)
plana_add_windows_exe_resources(plana_tests)

target_include_directories(plana_tests_objects PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/support"
    "${CMAKE_SOURCE_DIR}/engine/render/src"
    "${CMAKE_SOURCE_DIR}/engine/agent/src"
    "${CMAKE_SOURCE_DIR}/engine/anim/src"
    "${CMAKE_SOURCE_DIR}/engine/physics/src"
    "${CMAKE_SOURCE_DIR}/engine/particles/src"
    "${CMAKE_SOURCE_DIR}/engine/character/src"
    "${CMAKE_SOURCE_DIR}/engine/gameplay/src"
    "${CMAKE_SOURCE_DIR}/engine/render_extract/src"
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
        plana::video
        plana::ui
        plana::gameplay
        plana::render_extract
        plana::character
        plana::navigation
        plana::ai
        plana::runtime
        plana::launch
        plana::agent
        plana::cli_lib
        plana::games::third_person_sample
        plana::games::first_person_sample
        plana::games::horror_sample
        plana::games::template_3d
        $<$<BOOL:${PLANA_BUILD_COOKER}>:plana::cooker_lib>
        $<$<NOT:$<BOOL:${PLANA_HEADLESS_ONLY}>>:plana::editor>
)

add_dependencies(plana_tests plana_test_fake_acp_agent plana_test_crash_probe plana_cli)

if(TARGET plana_cook_default_assets)
    add_dependencies(plana_tests plana_cook_default_assets)
endif()

catch_discover_tests(plana_tests TEST_SPEC "~[perf]" ADD_TAGS_AS_LABELS)
catch_discover_tests(plana_tests TEST_SPEC "[perf]" ADD_TAGS_AS_LABELS PROPERTIES RUN_SERIAL TRUE)

add_test(
    NAME plana_cli_headless_10_frames
    COMMAND plana_cli --frames 10 --inspect
)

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
    add_test(
        NAME plana_localization_check
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_SOURCE_DIR}/scripts/check_localization.py" --quiet
    )
else()
    message(WARNING "Python 3 not found; the tests/scripts/test_*.py tests are not registered.")
endif()

# License guard (AGENTS.md rule `local-only-content`), independent of PLANA_ENFORCE_STYLE.
add_test(
    NAME plana_local_content_check
    COMMAND "${CMAKE_COMMAND}" "-DSOURCE_ROOT=${CMAKE_SOURCE_DIR}" -P "${CMAKE_SOURCE_DIR}/cmake/CheckLocalContentRefs.cmake"
)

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

add_test(
    NAME plana_doc_paths_check
    COMMAND "${CMAKE_COMMAND}" "-DSOURCE_ROOT=${CMAKE_SOURCE_DIR}" -P "${CMAKE_SOURCE_DIR}/cmake/CheckDocPaths.cmake"
)

add_test(
    NAME plana_architecture_check
    COMMAND "${CMAKE_COMMAND}" "-DSOURCE_ROOT=${CMAKE_SOURCE_DIR}" -P "${CMAKE_SOURCE_DIR}/cmake/CheckArchitecture.cmake"
)

# The repository-wide checks above read the whole tree, so a change in any module can break them: pre_pr_check.ps1
# runs label repo_checks together with the changed modules' tests.
foreach(PLANA_REPO_CHECK IN ITEMS
    plana_local_content_check
    plana_content_paths_check
    plana_app_icon_check
    plana_coding_style_check
    plana_doc_paths_check
    plana_architecture_check
    plana_localization_check
)
    if(TEST ${PLANA_REPO_CHECK})
        set_tests_properties(${PLANA_REPO_CHECK} PROPERTIES LABELS repo_checks)
    endif()
endforeach()
