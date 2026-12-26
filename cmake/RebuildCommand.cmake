# Writes down how the Editor builds this folder while the engine runs (plana::agent::AiChatRebuild): a program and its
# arguments, one a line, that the targets to build are added to. The compiler's environment goes with it, because the
# Editor runs outside the Visual Studio shell and entering one takes longer than compiling a file.
# A configure started outside that shell has nothing to write down and keeps what is there.
if(WIN32 AND NOT DEFINED ENV{INCLUDE} AND EXISTS "${CMAKE_BINARY_DIR}/rebuild_command.txt")
    return()
endif()
set(_command "${CMAKE_COMMAND}\n-E\nenv\n")
if(WIN32)
    foreach(_name IN ITEMS PATH INCLUDE LIB LIBPATH)
        string(APPEND _command "${_name}=$ENV{${_name}}\n")
    endforeach()
endif()
string(APPEND _command "${CMAKE_COMMAND}\n--build\n${CMAKE_BINARY_DIR}\n--target\n")
file(CONFIGURE OUTPUT "${CMAKE_BINARY_DIR}/rebuild_command.txt" CONTENT "@_command@" @ONLY NEWLINE_STYLE UNIX)
unset(_command)
