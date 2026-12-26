# Lets a build replace an executable that runs. Windows refuses to write or delete such a file but lets it be renamed,
# so right before the link the file moves to <executable>.running_<number> and a copy takes its place; the linker needs
# the old bytes for an incremental link. A program started later runs from the executable's own name, which a game DLL
# imports the engine from.
if(CMAKE_SCRIPT_MODE_FILE)
    file(GLOB _left_over "${PLANA_EXECUTABLE}.running_*")
    foreach(_file IN LISTS _left_over)
        file(REMOVE "${_file}")
    endforeach()
    if(NOT EXISTS "${PLANA_EXECUTABLE}")
        return()
    endif()
    # file(COPY) keeps the time stamp, which says whether the engine was linked again.
    set(_copy_folder "${PLANA_EXECUTABLE}.copy")
    file(COPY "${PLANA_EXECUTABLE}" DESTINATION "${_copy_folder}")
    set(_number 0)
    while(EXISTS "${PLANA_EXECUTABLE}.running_${_number}")
        math(EXPR _number "${_number} + 1")
    endwhile()
    file(RENAME "${PLANA_EXECUTABLE}" "${PLANA_EXECUTABLE}.running_${_number}")
    cmake_path(GET PLANA_EXECUTABLE FILENAME _name)
    file(RENAME "${_copy_folder}/${_name}" "${PLANA_EXECUTABLE}")
    # The renamed file goes at once when nothing runs from it.
    file(REMOVE "${PLANA_EXECUTABLE}.running_${_number}")
    file(REMOVE_RECURSE "${_copy_folder}")
    return()
endif()

set(PLANA_LINK_WHILE_RUNNING_SCRIPT "${CMAKE_CURRENT_LIST_FILE}")

function(plana_link_while_running EXECUTABLE)
    if(WIN32)
        add_custom_command(TARGET ${EXECUTABLE} PRE_LINK
            COMMAND "${CMAKE_COMMAND}" "-DPLANA_EXECUTABLE=$<TARGET_FILE:${EXECUTABLE}>"
                -P "${PLANA_LINK_WHILE_RUNNING_SCRIPT}"
            VERBATIM
        )
    endif()
endfunction()
