# Writes the module definition file that makes a game executable export the engine's functions to its game DLL
# (PLANA_GAME_MODULE_DLL). It does what CMake's WINDOWS_EXPORT_ALL_SYMBOLS does, minus the instantiations of standard
# library and function templates: the DLL compiles its own, and with them the list passes the 65535 exports a Windows
# executable can have (73194 on 2026-12-20, 11996 without).
#
# cmake -DPLANA_OBJECT_LIST=<file, one object per line> -DPLANA_OUTPUT_FILE=<def> -P WriteEngineExports.cmake
execute_process(
    COMMAND "${CMAKE_COMMAND}" -E __create_def "${PLANA_OUTPUT_FILE}.all" "${PLANA_OBJECT_LIST}"
    COMMAND_ERROR_IS_FATAL ANY
)
file(STRINGS "${PLANA_OUTPUT_FILE}.all" _exports)
# Decorated names: ??$ starts a function template, and ?$ with a lowercase name is a standard library class template.
list(FILTER _exports EXCLUDE REGEX "^[ \t]*[?][?][$]|^[ \t]*[?][^@ ]*@?[?][$][a-z_]")
list(JOIN _exports "\n" _text)
file(WRITE "${PLANA_OUTPUT_FILE}" "${_text}\n")
