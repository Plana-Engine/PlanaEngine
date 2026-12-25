# Cooking source assets with plana_cooker during the build: the one way for the engine's assets
# (tools/cooker/CMakeLists.txt) and the games' (cmake/PlanaGameProject.cmake).

# Adds the command that cooks SOURCE to KEY in COOKED_DIR and appends its stamp to OUT_STAMPS. Each source has a command of
# its own, so Ninja cooks only what changed and several at once (the cooker locks the shared manifest).
# STAMP_DIR lies in COOKED_DIR where people may delete that folder, so that deleting it cooks everything again.
# DEPENDS lists the other files the cook reads, such as a model's buffers and textures.
function(plana_cook_asset OUT_STAMPS)
    cmake_parse_arguments(PARSE_ARGV 1 _cook "" "SOURCE;KEY;COOKED_DIR;STAMP_DIR" "DEPENDS")
    string(REGEX REPLACE "[^A-Za-z0-9_.-]+" "_" _stamp_name "${_cook_KEY}")
    # Two keys can differ only in the characters replaced above.
    string(SHA256 _key_hash "${_cook_KEY}")
    string(SUBSTRING "${_key_hash}" 0 8 _key_hash)
    set(_stamp "${_cook_STAMP_DIR}/${_stamp_name}.${_key_hash}.stamp")
    get_property(_same_key_source GLOBAL PROPERTY "PLANA_COOK_SOURCE_OF_${_stamp}")
    if(_same_key_source)
        message(FATAL_ERROR
            "Two source assets cook to the same path '${_cook_KEY}':\n"
            "    ${_same_key_source}\n"
            "    ${_cook_SOURCE}\n"
            "The path leaves out the file extension. Rename one of the two files, or move it to another folder.")
    endif()
    set_property(GLOBAL PROPERTY "PLANA_COOK_SOURCE_OF_${_stamp}" "${_cook_SOURCE}")
    # Shipping games load block-compressed textures (BC7 color, BC5 normal maps: a quarter of the GPU memory). Encoding
    # takes minutes, so development builds cook RGBA8.
    set(_compression "")
    if(PLANA_SHIPPING)
        set(_compression --compress-textures)
    endif()
    # The cook of a model or an image also reads <name>.cook.json beside it.
    string(REGEX REPLACE "\\.[^./]+$" ".cook.json" _sidecar "${_cook_SOURCE}")
    if(EXISTS "${_sidecar}")
        list(APPEND _cook_DEPENDS "${_sidecar}")
    endif()
    add_custom_command(
        OUTPUT "${_stamp}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${_cook_COOKED_DIR}" "${_cook_STAMP_DIR}"
        COMMAND $<TARGET_FILE:plana_cooker>
            --input "${_cook_SOURCE}"
            --output "${_cook_COOKED_DIR}"
            --prefix "${_cook_KEY}"
            ${_compression}
        COMMAND "${CMAKE_COMMAND}" -E touch "${_stamp}"
        DEPENDS "${PLANA_COOKER_STAMP}" "${_cook_SOURCE}" ${_cook_DEPENDS}
        COMMENT "Cooking ${_cook_KEY}"
        VERBATIM
    )
    set(${OUT_STAMPS} ${${OUT_STAMPS}} "${_stamp}" PARENT_SCOPE)
endfunction()
