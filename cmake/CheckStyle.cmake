# Enforces PlanaEngine code style: file naming (.h/.cpp/.slang PascalCase), spelled-out words in identifiers (C++ and
# Slang), Slang line length and clang-format compliance.
# Architecture rules (header isolation, prefixes, inheritance) live in cmake/CheckArchitecture.cmake.
cmake_minimum_required(VERSION 3.25)

if(NOT DEFINED SOURCE_ROOT)
    message(FATAL_ERROR "SOURCE_ROOT must be provided to CheckStyle.cmake")
endif()

file(GLOB_RECURSE ALL_CODE_FILES
    LIST_DIRECTORIES false
    "${SOURCE_ROOT}/engine/*.h"
    "${SOURCE_ROOT}/engine/*.hpp"
    "${SOURCE_ROOT}/engine/*.cpp"
    "${SOURCE_ROOT}/engine/*.cc"
    "${SOURCE_ROOT}/engine/*.cxx"
    "${SOURCE_ROOT}/tools/*.h"
    "${SOURCE_ROOT}/tools/*.hpp"
    "${SOURCE_ROOT}/tools/*.cpp"
    "${SOURCE_ROOT}/tools/*.cc"
    "${SOURCE_ROOT}/tools/*.cxx"
    "${SOURCE_ROOT}/games/*.h"
    "${SOURCE_ROOT}/games/*.hpp"
    "${SOURCE_ROOT}/games/*.cpp"
    "${SOURCE_ROOT}/games/*.cc"
    "${SOURCE_ROOT}/games/*.cxx"
    "${SOURCE_ROOT}/tests/*.h"
    "${SOURCE_ROOT}/tests/*.hpp"
    "${SOURCE_ROOT}/tests/*.cpp"
    "${SOURCE_ROOT}/tests/*.cc"
    "${SOURCE_ROOT}/tests/*.cxx"
)
# Slang shaders follow the same names rule; clang-format does not format them, so their line length is checked here.
file(GLOB_RECURSE SLANG_FILES LIST_DIRECTORIES false "${SOURCE_ROOT}/engine/*.slang")

set(NAMING_ERRORS "")
foreach(FILE_PATH IN LISTS ALL_CODE_FILES)
    get_filename_component(FILE_NAME "${FILE_PATH}" NAME)
    if(NOT FILE_NAME MATCHES "^[A-Z][A-Za-z0-9]*\\.(h|cpp)$")
        list(APPEND NAMING_ERRORS
            "  - ${FILE_PATH} (must use PascalCase and .h/.cpp extension)")
    endif()
endforeach()

set(SLANG_LINE_LIMIT 120)
set(SLANG_LINE_ERRORS "")
foreach(FILE_PATH IN LISTS SLANG_FILES)
    get_filename_component(FILE_NAME "${FILE_PATH}" NAME)
    if(NOT FILE_NAME MATCHES "^[A-Z][A-Za-z0-9]*\\.slang$")
        list(APPEND NAMING_ERRORS "  - ${FILE_PATH} (must use PascalCase and .slang extension)")
    endif()
    # Characters CMake treats as list syntax become same-length placeholders before the text is split into lines.
    file(READ "${FILE_PATH}" SLANG_TEXT)
    string(REGEX REPLACE "[];[\\]" "_" SLANG_TEXT "${SLANG_TEXT}")
    string(REPLACE "\n" ";" SLANG_LINES "${SLANG_TEXT}")
    file(RELATIVE_PATH REL_PATH "${SOURCE_ROOT}" "${FILE_PATH}")
    set(LINE_NUMBER 0)
    foreach(LINE IN LISTS SLANG_LINES)
        math(EXPR LINE_NUMBER "${LINE_NUMBER} + 1")
        string(LENGTH "${LINE}" LINE_LENGTH)
        if(LINE_LENGTH GREATER SLANG_LINE_LIMIT)
            list(APPEND SLANG_LINE_ERRORS "  - ${REL_PATH}:${LINE_NUMBER} (${LINE_LENGTH} characters)")
        endif()
    endforeach()
endforeach()
if(SLANG_LINE_ERRORS)
    string(JOIN "\n" SLANG_LINE_TEXT ${SLANG_LINE_ERRORS})
    message(FATAL_ERROR
        "Slang lines longer than ${SLANG_LINE_LIMIT} characters (AGENTS.md rule `mechanical-formatting`; clang-format "
        "does not format .slang, so wrap them by hand the way .clang-format wraps C++):\n${SLANG_LINE_TEXT}")
endif()

if(NAMING_ERRORS)
    string(JOIN "\n" ERROR_TEXT ${NAMING_ERRORS})
    message(FATAL_ERROR
        "File names must be PascalCase with a .h/.cpp/.slang extension, like the type they hold (AGENTS.md rule "
        "`names`; rename the file and its includes):\n${ERROR_TEXT}")
endif()

# AGENTS.md rule `names`: identifiers spell words out (`Index`, not `Idx`; `Previous`, not `Prev`), so an agent never
# has to guess what a short form means (`CharMat` was a physics material, `LocalMat` a matrix). Allowed short forms are
# the ones every engine programmer reads the same way (Min, Max, Id, Uuid, Uv, Rgb, Gpu, Cpu, Fps, Ptr, Ref, Info,
# Params, Impl, Ui, Lod, Ik, Hdr, Lut, file formats) and the unit suffixes of the same rule (Sec, Ms, Deg, M, Mps...).
# Each entry is "<abbreviation>|<write this instead>". Only PascalCase identifiers are checked (lower-case tokens are
# third-party or JSON keys). scripts/check_python_names.py reads this list and EXTERNAL_NAMES from this file and applies
# them to the names Python files define, word by word (`foo_idx`); keep both lists as `set(<NAME>` ... `)` blocks.
set(BANNED_ABBREVIATIONS
    "Abs|Absolute"
    "Acc|Accessor or Accumulator"
    "Accel|Acceleration"
    "Accum|Accumulated"
    "Addr|Address"
    "Alloc|Allocation, Allocator or Allocate"
    "Ang|Angular"
    "Anim|Animation"
    "Aniso|Anisotropy"
    "Arb|AntiRollBar"
    "Arr|Array"
    "Att|Attachment"
    "Atten|Attenuation"
    "Attr|Attribute"
    "Attrs|Attributes"
    "Atts|Attachments"
    "Aux|Auxiliary"
    "Avail|Available"
    "Avg|Average"
    "Bp|BroadPhase"
    "Btn|Button"
    "Buf|Buffer"
    "Cam|Camera"
    "Canon|Canonical"
    "Cb|Callback"
    "Cfg|Config"
    "Chan|Channel"
    "Char|Character"
    "Clav|Clavicle"
    "Cmd|Command"
    "Cmds|Commands"
    "Cmp|Comparison"
    "Cnt|Count"
    "Coeff|Coefficient"
    "Comp|Component"
    "Comps|Components"
    "Coord|Coordinate"
    "Ctx|Context"
    "Cur|Current"
    "Curr|Current"
    "Cv|Condition"
    "Dbg|Debug"
    "Decel|Deceleration"
    "Def|Definition or Default"
    "Dep|Dependency"
    "Desc|Description (Descriptor for GPU descriptors)"
    "Dest|Destination"
    "Det|Determinant or Deterministic"
    "Dim|Dimension"
    "Dims|Dimensions"
    "Dir|Direction or Directory"
    "Disp|Display"
    "Dist|Distance"
    "Dst|Destination"
    "Dt|DeltaSec"
    "Dup|Duplicate"
    "Dur|Duration"
    "Elem|Element"
    "Ent|Entity"
    "Env|Environment"
    "Ep|EntryPoint"
    "Err|Error"
    "Est|Estimated"
    "Eval|Evaluate or Evaluation"
    "Evt|Event"
    "Exp|Exponent or Expression"
    "Expr|Expression"
    "Ext|Extension or Extent"
    "Exts|Extensions"
    "Feat|Feature"
    "Flt|Float"
    "Fmt|Format"
    "Fn|Function"
    "Frac|Fraction"
    "Func|Function"
    "Funcs|Functions"
    "Fwd|Forward"
    "Grp|Group"
    "Hi|High"
    "Horiz|Horizontal"
    "Ibm|InverseBindMatrix"
    "Ibms|InverseBindMatrices"
    "Idx|Index"
    "Iface|Interface"
    "Img|Image"
    "Imp|Impulse"
    "Ind|Indirect"
    "Init|Initialize or Initial"
    "Inst|Instance"
    "Inv|Inverse"
    "Iter|Iteration or Iterator"
    "Jnt|Joint"
    "Lat|Lateral"
    "Len|Length"
    "Lin|Linear"
    "Lo|Low"
    "Loc|Location"
    "Mag|Magnitude"
    "Mat|Matrix or Material"
    "Mats|Matrices"
    "Mem|Memory"
    "Millis|Ms (unit suffix)"
    "Milliseconds|Ms (unit suffix)"
    "Mod|Module"
    "Msg|Message"
    "Mul|Multiplier"
    "Mut|Mutable"
    "Nanos|Ns (unit suffix)"
    "Nav|Navigation"
    "Neg|Negative"
    "Norm|Normal or Normalized"
    "Nrm|Normal"
    "Obj|Object"
    "Occ|Occlusion"
    "Opt|Optional or Option"
    "Opts|Options"
    "Orig|Original"
    "Ortho|Orthogonal or Orthographic"
    "Perf|Performance"
    "Perp|Perpendicular"
    "Phys|Physics"
    "Pix|Pixel"
    "Pos|Position"
    "Pref|Preference or Prefix"
    "Prep|Prepared"
    "Prev|Previous"
    "Prim|Primitive"
    "Proc|Procedural"
    "Prof|Profile"
    "Pt|Point"
    "Rag|Ragdoll"
    "Rb|RigidBody"
    "Rec|Record"
    "Recv|Receive"
    "Rel|Relative"
    "Rem|Remainder or Remaining"
    "Ren|Renderer"
    "Req|Request"
    "Res|Result, Resource or Resolution"
    "Resp|Response"
    "Rg|RenderGraph"
    "Rng|Random (a random engine) or Range"
    "Rot|Rotation"
    "Rw|ReadWrite"
    "Samp|Sampler"
    "Scl|Scale"
    "Seconds|Sec (unit suffix)"
    "Seg|Segment"
    "Segs|Segments"
    "Sel|Selection"
    "Sem|Semaphore"
    "Sep|Separator"
    "Seq|Sequence"
    "Skel|Skeleton"
    "Sock|Socket"
    "Spec|Specular or Specification"
    "Sph|Sphere"
    "Sq|Squared"
    "Src|Source"
    "Str|String"
    "Susp|Suspension"
    "Sys|System"
    "Tan|Tangent for a tangent vector, or name the ratio for tan() of an angle (HalfFovSlope)"
    "Tbl|Table"
    "Tel|Telemetry"
    "Temp|Temporary"
    "Tex|Texture"
    "Tgt|Target"
    "Thresh|Threshold"
    "Tls|ThreadLocal"
    "Tmp|Temporary"
    "Topo|Topology"
    "Trans|Transform, Translation or Transition"
    "Tri|Triangle"
    "Tris|Triangles"
    "Txt|Text"
    "Uni|Uniform"
    "Unres|Unresolved"
    "Util|Utility"
    "Utils|Utilities"
    "Val|Value"
    "Vals|Values"
    "Vec|Vector"
    "Vecs|Vectors"
    "Veh|Vehicle"
    "Vehs|Vehicles"
    "Vel|Velocity"
    "Vert|Vertex"
    "Verts|Vertices"
    "Vis|Visible"
    "Vol|Volume"
    "Vtx|Vertex"
    "Wgt|Weight"
)
# Third-party API names that contain a banned word; our own names never go here.
set(EXTERNAL_NAMES
    "CalculateConstraintIndexToBodyIdxPair" "Init" "LengthSq" "TempAllocator" "TempAllocatorImpl"  # Jolt
    "GetContentRegionAvail" "GetMousePos" "SetNextWindowPos" "ImDrawCmd" "ImDrawVert"  # Dear ImGui
    "CmdBuffer" "CmdLists" "CmdListsCount" "DisplayPos" "ElemCount" "GetTexID" "IdxBuffer" "IdxOffset" "SetTexID"
    "TotalIdxCount" "TotalVtxCount" "VtxBuffer" "VtxOffset" "WorkPos"  # Dear ImGui members
    "SampleCmpLevelZero"  # Slang texture method
    "RayDesc"  # Slang ray query ray
    "SessionDesc" "TargetDesc" "SlangGlobalSessionDesc"  # Slang
    "TracyCZoneCtx"  # Tracy
    "DetourNavMesh" "DetourNavMeshBuilder" "DetourNavMeshQuery"  # Recast/Detour headers
    "YGNodeHasMeasureFunc" "YGNodeSetMeasureFunc"  # Yoga
    "FT_Init_FreeType"  # FreeType
    "MultiByteToWideChar" "WideCharToMultiByte" "InitializeProcThreadAttributeList" "UpdateProcThreadAttribute"
    "DeleteProcThreadAttributeList" "WinSock2"  # Win32
    "DbgHelp" "WinDbg" "SymFromAddr" "SymGetLineFromAddr64" "MaxNameLen" "AddrPC" "AddrFrame" "AddrStack"
    "AddrModeFlat"  # Win32 debug help library (platform/src/CrashHandler.cpp)
    "RelWithDebInfo"  # CMake build type
    "UniVRM"  # VRM's Unity importer
)
set(BANNED_WORDS "")
foreach(ENTRY IN LISTS BANNED_ABBREVIATIONS)
    string(REPLACE "|" ";" ENTRY_PARTS "${ENTRY}")
    list(GET ENTRY_PARTS 0 WORD)
    list(APPEND BANNED_WORDS "${WORD}")
endforeach()
list(JOIN BANNED_WORDS "|" BANNED_ALTERNATION)
# Only names in code are checked: comments and string literals are prose, log text or third-party keys, where plain
# English words such as "Hi", "Mod" or "Res" are not abbreviations. Removes, in this order, raw strings (`R"(...)"`,
# `R"json(...)json"`), string and character literals, `//` comments and `/* */` comments.
function(plana_strip_comments_and_strings TEXT_VARIABLE)
    set(TEXT "${${TEXT_VARIABLE}}")
    set(CODE "")
    while(TRUE)
        string(REGEX MATCH "(^|[^A-Za-z0-9_])R\"([A-Za-z0-9_]*)\\(" RAW_OPEN "${TEXT}")
        if(NOT RAW_OPEN)
            break()
        endif()
        set(RAW_DELIMITER "${CMAKE_MATCH_2}")
        string(FIND "${TEXT}" "${RAW_OPEN}" RAW_START)
        string(LENGTH "${RAW_OPEN}" RAW_OPEN_LENGTH)
        math(EXPR RAW_BODY_START "${RAW_START} + ${RAW_OPEN_LENGTH}")
        string(SUBSTRING "${TEXT}" 0 ${RAW_BODY_START} RAW_BEFORE)
        string(SUBSTRING "${TEXT}" ${RAW_BODY_START} -1 RAW_REST)
        string(FIND "${RAW_REST}" ")${RAW_DELIMITER}\"" RAW_END)
        if(RAW_END EQUAL -1)
            break()
        endif()
        string(LENGTH ")${RAW_DELIMITER}\"" RAW_CLOSE_LENGTH)
        math(EXPR RAW_AFTER_START "${RAW_END} + ${RAW_CLOSE_LENGTH}")
        string(SUBSTRING "${RAW_REST}" ${RAW_AFTER_START} -1 TEXT)
        string(APPEND CODE "${RAW_BEFORE}\")")
    endwhile()
    string(APPEND CODE "${TEXT}")
    string(REGEX REPLACE "\"([^\"\\\\\n]|\\\\.)*\"" "\"\"" CODE "${CODE}")
    string(REGEX REPLACE "'([^'\\\\\n]|\\\\.)+'" "' '" CODE "${CODE}")
    string(REGEX REPLACE "//[^\n]*" "" CODE "${CODE}")
    string(REGEX REPLACE "/\\*([^*]|\\*+[^*/])*\\*+/" " " CODE "${CODE}")
    set(${TEXT_VARIABLE} "${CODE}" PARENT_SCOPE)
endfunction()

# The word starts the name or follows a lower-case letter/digit, and ends the name or precedes a capital, digit or '_'
# (`Idx0` is caught like `Idx`). Math type names (`Vec3`, `Mat4`, Jolt `Mat44`) and colour standards (`Rec709`) are
# whole words, so they are replaced by '_' before the check.
set(BANNED_NAME_REGEX "^([A-Za-z0-9_]*[a-z0-9_])?(${BANNED_ALTERNATION})([A-Z0-9_][A-Za-z0-9_]*)?$")
set(WHOLE_WORD_REGEX "(Vec|Mat)[2-4]+|Rec(709|2020)")
set(ABBREVIATION_ERRORS "")
foreach(FILE_PATH IN LISTS ALL_CODE_FILES SLANG_FILES)
    file(READ "${FILE_PATH}" FILE_TEXT)
    plana_strip_comments_and_strings(FILE_TEXT)
    string(REGEX MATCHALL "[A-Za-z_][A-Za-z0-9_]*" FILE_IDENTIFIERS "${FILE_TEXT}")
    list(FILTER FILE_IDENTIFIERS INCLUDE REGEX "^[A-Z]")
    list(FILTER FILE_IDENTIFIERS EXCLUDE REGEX "^(ImGui|SDL_|VkDebugUtils|VK_|VMA_)")
    list(REMOVE_DUPLICATES FILE_IDENTIFIERS)
    list(FILTER FILE_IDENTIFIERS INCLUDE REGEX "${BANNED_NAME_REGEX}")
    list(FILTER FILE_IDENTIFIERS EXCLUDE REGEX "MatCap")
    foreach(HIT IN LISTS FILE_IDENTIFIERS)
        if(HIT IN_LIST EXTERNAL_NAMES)
            continue()
        endif()
        string(REGEX REPLACE "${WHOLE_WORD_REGEX}" "_" CHECKED_NAME "${HIT}")
        foreach(ENTRY IN LISTS BANNED_ABBREVIATIONS)
            string(REPLACE "|" ";" ENTRY_PARTS "${ENTRY}")
            list(GET ENTRY_PARTS 0 WORD)
            list(GET ENTRY_PARTS 1 REPLACEMENT)
            if(CHECKED_NAME MATCHES "^([A-Za-z0-9_]*[a-z0-9_])?${WORD}([A-Z0-9_][A-Za-z0-9_]*)?$")
                file(RELATIVE_PATH REL_PATH "${SOURCE_ROOT}" "${FILE_PATH}")
                list(APPEND ABBREVIATION_ERRORS "  - ${REL_PATH}: ${HIT} (write ${REPLACEMENT} instead of ${WORD})")
            endif()
        endforeach()
    endforeach()
endforeach()
if(ABBREVIATION_ERRORS)
    string(JOIN "\n" ABBREVIATION_TEXT ${ABBREVIATION_ERRORS})
    message(FATAL_ERROR
        "Identifiers use an abbreviation (AGENTS.md rule `names`). Spell the word out:\n"
        "${ABBREVIATION_TEXT}\n"
        "Where the hint lists several words, pick the one the name means; do not respell the short form (`Indx`). "
        "A name that belongs to a third-party API (Jolt, ImGui, SDL, Slang, Vulkan, Win32, ...) must keep its "
        "spelling: add it to EXTERNAL_NAMES in cmake/CheckStyle.cmake instead of renaming it, because some of that "
        "code (DevTools, Win32) only compiles on Windows.")
endif()

if(DEFINED CLANG_FORMAT_EXE AND EXISTS "${CLANG_FORMAT_EXE}" AND ALL_CODE_FILES AND CLANG_FORMAT_REQUIRED_MAJOR)
    # Other clang-format majors format differently; skip (not fail) so version drift on a
    # machine/runner does not break the build. Naming checks above still run.
    execute_process(
        COMMAND "${CLANG_FORMAT_EXE}" --version
        OUTPUT_VARIABLE CLANG_FORMAT_VERSION
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
    )
    if(NOT CLANG_FORMAT_VERSION MATCHES "version ${CLANG_FORMAT_REQUIRED_MAJOR}[.]")
        message(WARNING
            "Skipping clang-format check: ${CLANG_FORMAT_EXE} is not clang-format ${CLANG_FORMAT_REQUIRED_MAJOR} "
            "(${CLANG_FORMAT_VERSION}). Install clang-format 22.1.3 and reconfigure with -DPLANA_CLANG_FORMAT_EXE=<path>.")
        return()
    endif()
    # In batches: all files on one command line pass the Windows limit of 32767 characters, and clang-format then
    # never runs.
    set(FORMAT_FAILED FALSE)
    set(FORMAT_BATCH "")
    list(LENGTH ALL_CODE_FILES FORMAT_FILE_COUNT)
    set(FORMAT_FILE_INDEX 0)
    foreach(FILE_PATH IN LISTS ALL_CODE_FILES)
        list(APPEND FORMAT_BATCH "${FILE_PATH}")
        math(EXPR FORMAT_FILE_INDEX "${FORMAT_FILE_INDEX} + 1")
        list(LENGTH FORMAT_BATCH FORMAT_BATCH_SIZE)
        if(FORMAT_BATCH_SIZE EQUAL 100 OR FORMAT_FILE_INDEX EQUAL FORMAT_FILE_COUNT)
            execute_process(
                COMMAND "${CLANG_FORMAT_EXE}" --dry-run --Werror ${FORMAT_BATCH}
                WORKING_DIRECTORY "${SOURCE_ROOT}"
                RESULT_VARIABLE FORMAT_RESULT
            )
            if(NOT FORMAT_RESULT EQUAL 0)
                set(FORMAT_FAILED TRUE)
            endif()
            set(FORMAT_BATCH "")
        endif()
    endforeach()
    if(FORMAT_FAILED)
        message(FATAL_ERROR
            "clang-format style violation(s) detected (AGENTS.md rule `mechanical-formatting`). Run scripts/format.sh "
            "(or scripts/format.ps1); never format C++ by hand.")
    endif()
endif()
