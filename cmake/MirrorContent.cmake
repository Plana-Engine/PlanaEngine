# cmake -DPLANA_SOURCE=<content folder> -DPLANA_DESTINATION=<its copy beside the executable>
#       -DPLANA_COOKED_EXTENSIONS=<comma-separated extensions> -P cmake/MirrorContent.cmake
#
# Makes DESTINATION hold exactly the files of SOURCE a game reads as they are: not local/, not cooked/ (the cooker
# writes that folder of the copy) and no file of the extensions that are only read cooked. Runs in every build, because
# a copy made while configuring packages the old scenes after an edit.
file(GLOB_RECURSE _wanted RELATIVE "${PLANA_SOURCE}" "${PLANA_SOURCE}/*")
list(FILTER _wanted EXCLUDE REGEX "^(local|cooked)/")
string(REPLACE "." "\\." _extensions "${PLANA_COOKED_EXTENSIONS}")
string(REPLACE "," "|" _extensions "${_extensions}")
list(FILTER _wanted EXCLUDE REGEX "\\.(${_extensions})$")

file(GLOB_RECURSE _unwanted RELATIVE "${PLANA_DESTINATION}" "${PLANA_DESTINATION}/*")
list(FILTER _unwanted EXCLUDE REGEX "^cooked/")
if(_wanted)
    list(REMOVE_ITEM _unwanted ${_wanted})
endif()
foreach(_file IN LISTS _unwanted)
    file(REMOVE "${PLANA_DESTINATION}/${_file}")
endforeach()

foreach(_file IN LISTS _wanted)
    get_filename_component(_folder "${PLANA_DESTINATION}/${_file}" DIRECTORY)
    file(MAKE_DIRECTORY "${_folder}")
    # Compares the contents: file(COPY) compares times in whole seconds and keeps a file edited twice in one second.
    file(COPY_FILE "${PLANA_SOURCE}/${_file}" "${PLANA_DESTINATION}/${_file}" ONLY_IF_DIFFERENT)
endforeach()
