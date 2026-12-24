# Writes the hash of a program and its DLLs into a stamp file, only when it differs, so commands that depend on the stamp
# run again when the program does something else and not when it was only linked again.
#   cmake "-DPLANA_PROGRAM_FILES=<exe>;<dll>..." -DPLANA_OUTPUT_FILE=<stamp> -P cmake/WriteProgramHash.cmake

# A program without DLLs leaves an empty entry after its own.
list(REMOVE_ITEM PLANA_PROGRAM_FILES "")
set(_hashes "")
foreach(_file IN LISTS PLANA_PROGRAM_FILES)
    file(SHA256 "${_file}" _hash)
    string(APPEND _hashes "${_hash}\n")
endforeach()
file(CONFIGURE OUTPUT "${PLANA_OUTPUT_FILE}" CONTENT "${_hashes}" @ONLY)
