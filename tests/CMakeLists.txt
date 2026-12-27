add_compile_definitions(PLANA_LOG_CATEGORY=Test)
include(Catch)

add_executable(plana_test_fake_acp_agent support/FakeAcpAgent.cpp)
target_link_libraries(plana_test_fake_acp_agent PRIVATE plana::compiler_options plana::core)
plana_enable_exceptions(plana_test_fake_acp_agent)

add_executable(plana_test_crash_probe support/CrashProbe.cpp)
target_link_libraries(plana_test_crash_probe PRIVATE plana::compiler_options plana::core plana::platform)
plana_enable_exceptions(plana_test_crash_probe)
if(MSVC)
    # An incremental link of these small programs fails with LNK1235 after a pull that changed much of plana_core.
    target_link_options(plana_test_fake_acp_agent PRIVATE /INCREMENTAL:NO)
    target_link_options(plana_test_crash_probe PRIVATE /INCREMENTAL:NO)
endif()

# The test sources compile in an object library and plana_tests only links them. plana_tests waits for the helper
# programs and the cooked assets (add_dependencies below), and a target-level dependency makes Ninja build it before
# every source of the target: on plana_tests itself, compiling one test file would first build the whole engine, the
# CLI and the cooker. The CI clang-tidy jobs build one third of the objects each and rely on that not happening.
# Every Test*.cpp under tests/ (support/TestGpu.cpp included) is a test source: a new file joins on the next build.
file(GLOB_RECURSE PLANA_TEST_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/Test*.cpp")

# The include folders, paths and libraries a test source needs; the games after TARGET are the ones it links.
function(plana_configure_test_sources TARGET)
    plana_enable_exceptions(${TARGET})
    target_include_directories(${TARGET} PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/support"
        "${CMAKE_SOURCE_DIR}/engine/render/src"
        "${CMAKE_SOURCE_DIR}/engine/agent/src"
        "${CMAKE_SOURCE_DIR}/engine/anim/src"
        "${CMAKE_SOURCE_DIR}/engine/physics/src"
        "${CMAKE_SOURCE_DIR}/engine/gameplay/src"
        "${CMAKE_SOURCE_DIR}/engine/render_extract/src"
        "${CMAKE_SOURCE_DIR}/engine/runtime/src"
        "${CMAKE_SOURCE_DIR}/engine/ui/src"
        "${CMAKE_SOURCE_DIR}/tools/cooker/src"
        "${CMAKE_SOURCE_DIR}/tools/editor/src"
    )

    target_compile_definitions(${TARGET}
        PRIVATE
            $<$<BOOL:${PLANA_BUILD_EDITOR}>:PLANA_BUILD_EDITOR=1>
            PLANA_TEST_GOLDEN_DIR="${CMAKE_CURRENT_SOURCE_DIR}/golden"
            PLANA_TEST_CONTENT_DIR="${CMAKE_SOURCE_DIR}/content"
            PLANA_TEST_GAME_CONTENT_DIR="${CMAKE_CURRENT_SOURCE_DIR}/content"
            PLANA_TEST_SYSTEM_ORDER_DIR="${CMAKE_CURRENT_SOURCE_DIR}/games/system_order"
            PLANA_TEST_MOTION_VARIANT_DIR="${CMAKE_CURRENT_SOURCE_DIR}/games/third_person_sample/motion_variants"
            PLANA_TEST_FAKE_ACP_AGENT_PATH="$<TARGET_FILE:plana_test_fake_acp_agent>"
            PLANA_TEST_CRASH_PROBE_PATH="$<TARGET_FILE:plana_test_crash_probe>"
            PLANA_TEST_LAUNCHER_PAGE_DIR="${CMAKE_SOURCE_DIR}/tools/launcher/ui"
            PLANA_TEST_LAUNCHER_PAGE_PROBE="${CMAKE_CURRENT_SOURCE_DIR}/launcher/launcher_page_probe.js"
            PLANA_TEST_CLI_PATH="$<TARGET_FILE:plana_cli>"
            PLANA_TEST_CMAKE_COMMAND="${CMAKE_COMMAND}"
            PLANA_TEST_CMAKE_GENERATOR="${CMAKE_GENERATOR}"
            PLANA_TEST_CMAKE_MAKE_PROGRAM="${CMAKE_MAKE_PROGRAM}"
            $<$<BOOL:${PLANA_BUILD_COOKER}>:PLANA_HAS_COOKER=1>
    )

    target_link_libraries(${TARGET}
        PUBLIC
            plana::compiler_options
            Catch2::Catch2WithMain
            lodepng
            plana::core
            plana::net
            plana::platform
            plana::asset
            plana::rhi
            plana::render
            plana::world
            plana::particles
            plana::physics
            plana::anim
            plana::cloth
            plana::audio
            plana::video
            plana::ui
            plana::gameplay
            plana::render_extract
            plana::navigation
            plana::ai
            plana::runtime
            plana::launch
            plana::agent
            plana::cli_lib
            plana::launcher_lib
            $<$<BOOL:${PLANA_BUILD_COOKER}>:plana::cooker_lib>
            $<$<BOOL:${PLANA_BUILD_COOKER}>:bc7enc::bc7enc>
            $<$<BOOL:${PLANA_BUILD_EDITOR}>:plana::editor>
    )
    # TestGamepad.cpp plugs SDL's virtual gamepads into the real Platform.
    if(NOT PLANA_HEADLESS_ONLY)
        target_link_libraries(${TARGET} PUBLIC SDL3::SDL3)
    endif()
    plana_link_game_modules(${TARGET} ${ARGN})
endfunction()

get_property(PLANA_TEST_GAMES GLOBAL PROPERTY PLANA_GAME_PROJECTS)
add_library(plana_tests_objects OBJECT ${PLANA_TEST_SOURCES})
plana_configure_test_sources(plana_tests_objects ${PLANA_TEST_GAMES})

add_executable(plana_tests)
target_link_libraries(plana_tests PRIVATE plana_tests_objects)
plana_add_windows_exe_resources(plana_tests)
plana_record_build(plana_tests plana_tests)
plana_link_while_running(plana_tests)

add_dependencies(plana_tests plana_test_fake_acp_agent plana_test_crash_probe plana_cli)

if(TARGET plana_cook_default_assets)
    add_dependencies(plana_tests plana_cook_default_assets)
endif()

# `ninja plana_<game>_tests` builds and links the tests of one game alone, for work on that game; CTest and CI run them
# as a part of plana_tests.
foreach(PLANA_TEST_GAME IN LISTS PLANA_TEST_GAMES)
    file(GLOB PLANA_TEST_GAME_SOURCES CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/games/${PLANA_TEST_GAME}/Test*.cpp")
    add_executable(plana_${PLANA_TEST_GAME}_tests EXCLUDE_FROM_ALL
        games/TestGameSystemOrder.cpp
        support/TestGpu.cpp
        ${PLANA_TEST_GAME_SOURCES}
    )
    plana_configure_test_sources(plana_${PLANA_TEST_GAME}_tests ${PLANA_TEST_GAME})
    # The CI clang-tidy jobs take every source from compile_commands.json, where plana_tests has these already.
    set_target_properties(plana_${PLANA_TEST_GAME}_tests PROPERTIES EXPORT_COMPILE_COMMANDS OFF)
    if(TARGET plana_cook_default_assets)
        add_dependencies(plana_${PLANA_TEST_GAME}_tests plana_cook_default_assets)
    endif()
endforeach()

catch_discover_tests(plana_tests TEST_SPEC "~[perf]" ADD_TAGS_AS_LABELS)
catch_discover_tests(plana_tests TEST_SPEC "[perf]~[benchmark]" ADD_TAGS_AS_LABELS PROPERTIES RUN_SERIAL TRUE)

# A game DLL takes the engine from its executable, so its test is a program of its own with a DLL of its own; plana_tests
# links every game statically.
if(PLANA_GAME_MODULE_DLL)
    add_library(plana_game_library_tests_objects OBJECT
        game_library/EditorRebuildTests.cpp
        game_library/GameLibraryTests.cpp
    )
    plana_configure_test_sources(plana_game_library_tests_objects)
    target_compile_definitions(plana_game_library_tests_objects PRIVATE
        PLANA_TEST_GAME_LIBRARY="plana_game_library_tests_game${CMAKE_SHARED_MODULE_SUFFIX}"
    )
    add_executable(plana_game_library_tests)
    target_link_libraries(plana_game_library_tests PRIVATE plana_game_library_tests_objects)
    plana_add_windows_exe_resources(plana_game_library_tests)
    add_dependencies(plana_game_library_tests plana_test_fake_acp_agent)
    foreach(PLANA_GP_KEY IN ITEMS ModuleTarget ModuleHeader ModuleClass)
        get_property(PLANA_GP_${PLANA_GP_KEY} GLOBAL PROPERTY PLANA_GAME_PROJECT_horror_sample_${PLANA_GP_KEY})
    endforeach()
    plana_add_game_library(plana_game_library_tests_game plana_game_library_tests
        ${PLANA_GP_ModuleTarget} "${PLANA_GP_ModuleHeader}" "${PLANA_GP_ModuleClass}")
    # Run as one CTest test: discovery would start the program while its DLL is still being built.
    add_test(NAME plana_game_library_tests COMMAND plana_game_library_tests)
    set_tests_properties(plana_game_library_tests PROPERTIES LABELS "runtime;game_library")
endif()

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
    if(TARGET plana_cooker)
        set_property(TEST plana_cook_rebuild_test APPEND PROPERTY ENVIRONMENT "PLANA_COOKER=$<TARGET_FILE:plana_cooker>")
    endif()
    # Linux only: it checks files, which are the same on Windows, and takes minutes there. The sanitizers slow it too.
    if(NOT WIN32 AND PLANA_SANITIZER STREQUAL "")
        add_test(
            NAME plana_release_check
            COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_SOURCE_DIR}/scripts/release/check_release.py"
                --bin "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}"
        )
    endif()
    add_test(
        NAME plana_localization_check
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_SOURCE_DIR}/scripts/check/check_localization.py" --quiet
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

if(PLANA_ENFORCE_STYLE AND Python3_Interpreter_FOUND)
    add_test(
        NAME plana_coding_style_check
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_SOURCE_DIR}/scripts/check/check_style.py"
            --source-root "${CMAKE_SOURCE_DIR}"
            --clang-format "${PLANA_CLANG_FORMAT_EXE}"
            --clang-format-major "${PLANA_CLANG_FORMAT_REQUIRED_MAJOR}"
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
