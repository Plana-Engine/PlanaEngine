# Arranges the solution of the `visual-studio` preset (open_solution.bat) for reading and debugging the code: projects in
# the repository's folders, headers and shaders listed beside the sources, and F5 on the Editor. Ninja builds skip it.
#
# Include after project() and before the first target.

if(NOT CMAKE_GENERATOR MATCHES "Visual Studio")
    return()
endif()

set_property(GLOBAL PROPERTY USE_FOLDERS ON)
# MSBuild compiles the files of a project one by one unless told otherwise; these share one process limit among projects.
set(CMAKE_VS_GLOBALS "UseMultiToolTask=true" "EnforceProcessCountAcrossBuilds=true")

function(_plana_arrange_solution_directory DIRECTORY)
    get_property(_targets DIRECTORY "${DIRECTORY}" PROPERTY BUILDSYSTEM_TARGETS)
    cmake_path(RELATIVE_PATH DIRECTORY BASE_DIRECTORY "${CMAKE_SOURCE_DIR}" OUTPUT_VARIABLE _folder)
    set(_main_target "")
    set(_main_source_count 0)
    foreach(_target IN LISTS _targets)
        set_target_properties(${_target} PROPERTIES FOLDER "${_folder}")
        get_target_property(_type ${_target} TYPE)
        get_target_property(_sources ${_target} SOURCES)
        list(LENGTH _sources _source_count)
        if(_type MATCHES "^(STATIC_LIBRARY|OBJECT_LIBRARY|EXECUTABLE)$" AND _source_count GREATER _main_source_count)
            set(_main_target ${_target})
            set(_main_source_count ${_source_count})
        endif()
    endforeach()
    # Headers and shaders belong to no target, so the project with the most sources of the directory lists them.
    if(_main_target)
        file(GLOB_RECURSE _files CONFIGURE_DEPENDS "${DIRECTORY}/*.h" "${DIRECTORY}/*.slang")
        target_sources(${_main_target} PRIVATE ${_files})
    endif()

    get_property(_subdirectories DIRECTORY "${DIRECTORY}" PROPERTY SUBDIRECTORIES)
    foreach(_subdirectory IN LISTS _subdirectories)
        _plana_arrange_solution_directory("${_subdirectory}")
    endforeach()
endfunction()

function(_plana_arrange_solution)
    get_property(_subdirectories DIRECTORY "${CMAKE_SOURCE_DIR}" PROPERTY SUBDIRECTORIES)
    foreach(_subdirectory IN LISTS _subdirectories)
        _plana_arrange_solution_directory("${_subdirectory}")
    endforeach()
    set_property(DIRECTORY "${CMAKE_SOURCE_DIR}" PROPERTY VS_STARTUP_PROJECT plana_cli)
    set_target_properties(plana_cli PROPERTIES
        VS_DEBUGGER_WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        VS_DEBUGGER_COMMAND_ARGUMENTS "--editor --content-root \"${CMAKE_SOURCE_DIR}/content\" --maximized")
endfunction()

cmake_language(DEFER DIRECTORY "${CMAKE_SOURCE_DIR}" CALL _plana_arrange_solution)
