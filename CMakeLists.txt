cmake_minimum_required(VERSION 3.5)

project(quickjs C)

message("")
string(ASCII 27 ESC)
message("${ESC}[1;36m== ${PROJECT_NAME} ==${ESC}[0m")

# Keep the configure probes quiet; results are summarized below.
set(CMAKE_REQUIRED_QUIET ON)

set(DISABLE_WERROR TRUE)

if(CACHE{CMAKE_BUILD_TYPE})
  set_property(CACHE CMAKE_BUILD_TYPE PROPERTY STRINGS Debug Release MinSizeRel RelWithDebInfo)
endif(CACHE{CMAKE_BUILD_TYPE})

if(NOT WASI AND "${CMAKE_SYSTEM_NAME}" STREQUAL "WASI")
  set(WASI 1) # the wasi-sdk toolchain only sets CMAKE_SYSTEM_NAME
endif(NOT WASI AND "${CMAKE_SYSTEM_NAME}" STREQUAL "WASI")
if("${CMAKE_C_COMPILER}" MATCHES "wasicc$")
  # wasienv wraps clang and injects its own stubs (signal, getpid, pthread, dlfcn, ...) in place of the wasi-libc emulation
  set(WASIENV 1)
  set(WASI 1)
endif("${CMAKE_C_COMPILER}" MATCHES "wasicc$")

option(BUILD_STATIC_LIBS "Build libquickjs.a" ON)

option(CONFIG_ATOMICS "Enable atomics" ON)

if(WASI OR EMSCRIPTEN)
  if(WASI)
    # WASI builds have no JS glue, so the build product is the raw .wasm module. Emscripten instead ships its own
    # JS/Node runtime alongside the .wasm (the default CMAKE_EXECUTABLE_SUFFIX of .js), which supplies the syscall shims
    # that quickjs-libc.c needs (fork, dlopen, popen, socket calls, ...) and that a bare .wasm module has no way to
    # satisfy on its own.
    set(CMAKE_EXECUTABLE_SUFFIX ".wasm")
    set(CMAKE_SKIP_RPATH TRUE) # wasm-ld has no -rpath
    # signal(), getpid() and clock() come from the wasi-libc emulation libraries
    if(NOT WASIENV)
      add_definitions(-D_WASI_EMULATED_SIGNAL -D_WASI_EMULATED_GETPID -D_WASI_EMULATED_PROCESS_CLOCKS)
      link_libraries(wasi-emulated-signal wasi-emulated-getpid wasi-emulated-process-clocks)
    else(NOT WASIENV)
      link_libraries(wasi-emulated-signal)
    endif(NOT WASIENV)
  endif(WASI)
  option(CONFIG_WORKER "Enable Worker" OFF)
  option(CONFIG_DLFCN "Enable dlfcn module loader" OFF)
else(WASI OR EMSCRIPTEN)
  option(CONFIG_WORKER "Enable Worker" ON)
  option(CONFIG_DLFCN "Enable dlfcn module loader" ON)
endif(WASI OR EMSCRIPTEN)

if(WASI)
  # wasi-libc has no sockets, which the debugger transport needs
  option(QUICKJS_DEBUGGER "Enable the debugger (quickjs-debugger*.c and its hooks in quickjs.c)" OFF)
else(WASI)
  option(QUICKJS_DEBUGGER "Enable the debugger (quickjs-debugger*.c and its hooks in quickjs.c)" ON)
endif(WASI)

if(CONFIG_WORKER)
  set(USE_WORKER "${CONFIG_WORKER}")
endif(CONFIG_WORKER)

if(NOT CONFIG_WORKER)
  add_definitions(-DCONFIG_NO_WORKER)
endif(NOT CONFIG_WORKER)
if(NOT CONFIG_ATOMICS)
  add_definitions(-DCONFIG_NO_ATOMICS)
endif(NOT CONFIG_ATOMICS)
if(WASIENV)
  # the wasienv stub pthread.h has no usable static mutex initializer
  set(CONFIG_ATOMICS OFF CACHE BOOL "Enable atomics" FORCE)
  add_definitions(-DCONFIG_NO_ATOMICS)
endif(WASIENV)

if(EMSCRIPTEN)
  option(EMSCRIPTEN_ALLOW_MEMORY_GROWTH "Allow the wasm heap to grow at runtime" ON)
  if(EMSCRIPTEN_ALLOW_MEMORY_GROWTH)
    set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} -sALLOW_MEMORY_GROWTH=1")
  endif(EMSCRIPTEN_ALLOW_MEMORY_GROWTH)
  # quickjs-libc.c calls popen()/pclose() (used by std.popen()), which the wasm sandbox has no equivalent for. Leave the
  # symbol unresolved at link time instead of failing the build; std.popen() will simply be unavailable at runtime.
  set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} -sERROR_ON_UNDEFINED_SYMBOLS=0")

  option(EMSCRIPTEN_BUILD_REPL_HTML "Also emit qjs.html: a browser demo page driving the qjs REPL" ON)
  if(EMSCRIPTEN_BUILD_REPL_HTML)
    set(CMAKE_EXECUTABLE_SUFFIX ".html")
    # qjs.c's normal interactive REPL blocks mid-interpreter waiting for the next byte of stdin, which in the browser
    # would require Asyncify - and Asyncify can't unwind/rewind through JS_CallInternal()'s use of alloca(). So qjs.html
    # is instead built from a small eval-one-line driver (see cmake/emscripten/qjs-repl-wasm.c) that the page calls
    # synchronously per Enter key press: no blocking read, no Asyncify.
    set(CMAKE_EXE_LINKER_FLAGS
        "${CMAKE_EXE_LINKER_FLAGS} -sEXPORTED_RUNTIME_METHODS=[\"ccall\",\"cwrap\",\"UTF8ToString\"] --shell-file \"${CMAKE_CURRENT_SOURCE_DIR}/cmake/emscripten/shell-repl.html\""
    )
  endif(EMSCRIPTEN_BUILD_REPL_HTML)
endif(EMSCRIPTEN)

option(CONFIG_FIND_MODULE "Resolve bare module names on the module search path (quickjs-find-module.c)" ON)
option(CONFIG_ALL_UNICODE "Enable all-Unicode support" OFF)
option(CONFIG_CHECK_JSVALUE "JSValue consistency mode" OFF)

set(CMAKE_MESSAGE_LOG_LEVEL_SAVED "${CMAKE_MESSAGE_LOG_LEVEL}")
set(CMAKE_MESSAGE_LOG_LEVEL WARNING)
include(FindThreads)
set(CMAKE_MESSAGE_LOG_LEVEL "${CMAKE_MESSAGE_LOG_LEVEL_SAVED}")
include(CheckIncludeFile)
include(CheckFunctionExists)
include(CheckSymbolExists)
include(CheckTypeSize)
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/UseMultiArch.cmake)
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/check-libraries.cmake)
# qjs-modules provides the shared cmake helpers, so it has to be present this early
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/FetchQJSModule.cmake)
qjs_module_option(Modules ON)
# the shared helpers are needed even when MODULE_MODULES is OFF (a qjs-* project that
# builds quickjs nested switches every module off, qjs-modules included)
if(NOT QJS_MODULES_DIR)
  qjs_module_source_dir(Modules _qjs_modules_dir)
  set(QJS_MODULES_DIR "${_qjs_modules_dir}" CACHE INTERNAL "Source directory of qjs-modules")
endif()
include(${QJS_MODULES_DIR}/cmake/Functions.cmake)
include(${QJS_MODULES_DIR}/cmake/Checks.cmake)
include(${QJS_MODULES_DIR}/cmake/Compat.cmake)
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/try-compiler.cmake)
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/CheckFlags.cmake)
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/check-shared.cmake)
include(${CMAKE_CURRENT_SOURCE_DIR}/defs.cmake)
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/FindQuickJS.cmake)

execute_process(
  COMMAND ${CMAKE_C_COMPILER} -dumpmachine
  OUTPUT_VARIABLE HOST_SYSTEM_NAME
  OUTPUT_STRIP_TRAILING_WHITESPACE)

string(REGEX REPLACE "-unknown-" "-" SYSTEM_NAME "${SYSTEM_NAME}")
string(REGEX REPLACE "android[0-9]*" "android" SYSTEM_NAME "${SYSTEM_NAME}")
string(REGEX REPLACE "-unknown-" "-" HOST_SYSTEM_NAME "${HOST_SYSTEM_NAME}")
string(REGEX REPLACE "android[0-9]*" "android" HOST_SYSTEM_NAME "${HOST_SYSTEM_NAME}")

set(HOST_SYSTEM "${HOST_SYSTEM_NAME}")
set(TARGET_SYSTEM "${HOST_SYSTEM_NAME}")

set(MSYS
    FALSE
    CACHE BOOL "Msys system")
if(HOST_SYSTEM_NAME MATCHES msys)
  set(MSYS TRUE)
endif(HOST_SYSTEM_NAME MATCHES msys)
check_c_standard_flag(c99)

if(MSYS OR CYGWIN)
  list(APPEND CMAKE_C_FLAGS -D_GNU_SOURCE=1 -D_FORTIFY_SOURCE=1 -D_XOPEN_SOURCE=600 -D__OPTIMIZE__=1 -include alloca.h)
endif()

if(C_STANDARD_FLAG)
  set(CMAKE_C_FLAGS ${CMAKE_C_FLAGS} ${C_STANDARD_FLAG})
  # list(APPEND CMAKE_C_FLAGS ${C_STANDARD_FLAG})
  string(REPLACE ";" " " CMAKE_C_FLAGS "${CMAKE_C_FLAGS} ${C_STANDARD_FLAG}")
endif(C_STANDARD_FLAG)

configure_quickjs()
configure_quickjs_module_path()

if(NOT QUICKJS_BUILD_ROOT)
  set(QUICKJS_BUILD_ROOT "${CMAKE_CURRENT_BINARY_DIR}")
endif(NOT QUICKJS_BUILD_ROOT)

message_table(
  "Platform"
  "host"
  "${HOST_SYSTEM}"
  "target"
  "${SYSTEM_NAME}"
  "compiler"
  "${CMAKE_C_COMPILER}"
  "build type"
  "${CMAKE_BUILD_TYPE}"
  "C standard"
  "${C_STANDARD_VALUE}"
  "arch libdir"
  "${CMAKE_ARCH_LIBDIR}")

#[[if(NOT DEFINED BUILD_SHARED_LIBS)
  set(BUILD_SHARED_LIBS "${SUPPORT_SHARED_LIBS}" CACHE BOOL "Build quickjs as shared library")
endif(NOT DEFINED BUILD_SHARED_LIBS)]]

option(BUILD_SHARED_LIBS "Build shared libraries" ${SUPPORT_SHARED_LIBS})

if("${SYSTEM_NAME}" MATCHES ".*wasi"
   OR WASI
   OR EMSCRIPTEN)
  # message(STATUS "\x1b[1;31mwasienv WASM build\x1b[0m")
  set(BUILD_SHARED_LIBS FALSE)
  set(ENABLE_SHARED FALSE)
elseif(WIN32 OR MINGW)
  set(SOCKET_LIBRARIES ws2_32)
  set(BUILD_SHARED_LIBS TRUE)
endif()
set(SOCKET_LIBRARIES
    "${SOCKET_LIBRARIES}"
    CACHE STRING "Socket libraries")

# link_libraries( ${LIBM} ${LIBPTHREAD})

if(QUICKJS_DEBUGGER)
  set(QUICKJS_DEBUGGER 1)
  # add_definitions(-DQUICKJS_DEBUGGER)
  list(APPEND CMAKE_REQUIRED_DEFINITIONS -D_DEFAULT_SOURCE=1 -D_BSD_SOURCE=1)
  check_include_file("netdb.h" HAVE_NETDB_H)
  if(HAVE_NETDB_H)
    list(APPEND CMAKE_REQUIRED_INCLUDES netdb.h)
  endif(HAVE_NETDB_H)

  # check_function_exists(gethostbyname_r HAVE_GETHOSTBYNAME_R)
  check_function_exists(gethostbyname HAVE_GETHOSTBYNAME)
  if(NOT HAVE_GETHOSTBYNAME)
    check_include_file("arpa/inet.h" HAVE_ARPA_INET_H)
    if(HAVE_ARPA_INET_H)
      list(APPEND CMAKE_REQUIRED_INCLUDES arpa/inet.h)
    endif(HAVE_ARPA_INET_H)

    check_function_exists(inet_pton HAVE_INET_PTON)
    if(NOT HAVE_INET_PTON)
      check_function_exists(inet_aton HAVE_INET_ATON)
    endif(NOT HAVE_INET_PTON)
  endif(NOT HAVE_GETHOSTBYNAME)
endif(QUICKJS_DEBUGGER)

if(CMAKE_BUILD_TYPE MATCHES "Debug")
  set(DEBUG ON)
else(CMAKE_BUILD_TYPE MATCHES "Debug")
  set(DEBUG OFF)
endif(CMAKE_BUILD_TYPE MATCHES "Debug")
add_definitions(-DNDEBUG)

string(REPLACE "-O3" "-O2" CMAKE_C_FLAGS "${CMAKE_C_FLAGS}")

if(ANDROID)
  string(REPLACE "-O3" "-O1" CMAKE_C_FLAGS_DEBUG "${CMAKE_C_FLAGS_DEBUG}")
else(ANDROID)
  string(REPLACE "-O3" "-O0" CMAKE_C_FLAGS_DEBUG "${CMAKE_C_FLAGS_DEBUG}")
endif(ANDROID)

set(DUMP OFF)

option(DUMP_GC "Enable dump GC" ${DUMP})
option(DUMP_MEM "Enable dump MEM" ${DUMP})
option(DUMP_OBJECTS "Enable dump OBJECTS" OFF)
option(DUMP_SHAPES "Enable dump SHAPES" OFF)
option(DUMP_CC_TABLE "Enable dump CC_TABLE" ${DUMP})
option(DUMP_GC_FREE "Enable dump GC_FREE" ${DUMP})
option(DUMP_PROMISE "Enable dump PROMISE" OFF)
option(DUMP_REOP "Enable dump REOP" OFF)
option(DUMP_TABLE_SIZE "Enable dump TABLE_SIZE" ${DUMP})
option(DUMP_MODULE_RESOLVE "Enable dump MODULE_RESOLVE" OFF)
option(DUMP_READ_OBJECT "Enable dump READ_OBJECT" OFF)
option(DUMP_BYTECODE "Enable dump BYTECODE" OFF)
option(DUMP_LEAKS "Enable dump LEAKS" ${DUMP})

set(DUMP_REDIR
    ""
    CACHE STRING "printf-like macro for all DUMP_* options")

if("${DUMP_REDIR}" STREQUAL "printf")
  set(DUMP_REDIR "")
endif("${DUMP_REDIR}" STREQUAL "printf")

if("${DUMP_REDIR}" STREQUAL "")
  set(DUMP_MACRO
      OFF
      CACHE INTERNAL "Enable dump macro")
  # unset(DUMP_REDIR)
  set(DUMP_DEFINE "")
else("${DUMP_REDIR}" STREQUAL "")
  set(DUMP_MACRO
      ON
      CACHE INTERNAL "Enable dump macro")
  if(NOT "${DUMP_REDIR}" MATCHES ".*[()].*")
    set(DUMP_REDIR "${DUMP_REDIR}(__VA_ARGS__)")
  endif(NOT "${DUMP_REDIR}" MATCHES ".*[()].*")

  set(DUMP_DEFINE
      "\n#ifdef BUILD_QUICKJS\n/* printf - Redirect output */\n#define printf(...) ${DUMP_REDIR}\n\n#define errprintf(...) fprintf(stderr, __VA_ARGS__)\n#endif /* BUILD_QUICKJS */\n"
  )
endif("${DUMP_REDIR}" STREQUAL "")

foreach(
  DEF
  DUMP_GC
  DUMP_MEM
  DUMP_OBJECTS
  DUMP_SHAPES
  DUMP_CC_TABLE
  DUMP_GC_FREE
  DUMP_PROMISE
  DUMP_REOP
  DUMP_TABLE_SIZE
  DUMP_MODULE_RESOLVE
  DUMP_READ_OBJECT
  DUMP_BYTECODE
  DUMP_LEAKS)
  if(${${DEF}})
    add_definitions(-D${DEF}=1)
  endif(${${DEF}})
endforeach(
  DEF
  DUMP_GC
  DUMP_MEM
  DUMP_OBJECTS
  DUMP_SHAPES
  DUMP_CC_TABLE
  DUMP_GC_FREE
  DUMP_PROMISE
  DUMP_REOP
  DUMP_TABLE_SIZE
  DUMP_MODULE_RESOLVE
  DUMP_READ_OBJECT
  DUMP_BYTECODE
  DUMP_LEAKS)

if(SYSTEM_NAME MATCHES "diet")
  set(DIET
      TRUE
      CACHE BOOL "dietlibc")
  set(LIBDL
      ""
      CACHE STRING "dl library" FORCE)
endif(SYSTEM_NAME MATCHES "diet")
if(DIET)
  set(BUILD_SHARED_LIBS OFF)
endif(DIET)

if(NOT BUILD_SHARED_LIBS)
  set(BUILD_STATIC_LIBS
      ON
      CACHE BOOL "Build static libraries")
endif(NOT BUILD_SHARED_LIBS)
if(NOT BUILD_STATIC_LIBS AND NOT BUILD_SHARED_LIBS)
  set(BUILD_SHARED_LIBS
      ON
      CACHE BOOL "Build shared libraries")
endif(NOT BUILD_STATIC_LIBS AND NOT BUILD_SHARED_LIBS)

if(BUILD_STATIC_LIBS)
  set(A_NAME ${PROJECT_NAME})
  set(SO_NAME ${PROJECT_NAME}-shared)
  set(DLL_TARGETS)
  if(NOT QUICKJS_LIBRARY)
    set(QUICKJS_LIBRARY
        "${A_NAME}"
        CACHE PATH "QuickJS library" FORCE)
  endif(NOT QUICKJS_LIBRARY)
endif(BUILD_STATIC_LIBS)

if(BUILD_SHARED_LIBS AND SUPPORT_SHARED_LIBS)
  set(A_NAME ${PROJECT_NAME}-static)
  set(SO_NAME ${PROJECT_NAME})
  set(DLL_TARGETS ${SO_NAME})
  if(NOT QUICKJS_LIBRARY)
    set(QUICKJS_LIBRARY
        "${SO_NAME}"
        CACHE PATH "QuickJS library" FORCE)
  endif(NOT QUICKJS_LIBRARY)
endif(BUILD_SHARED_LIBS AND SUPPORT_SHARED_LIBS)

link_directories("${CMAKE_CURRENT_BINARY_DIR}")
include_directories("${CMAKE_CURRENT_BINARY_DIR};${CMAKE_CURRENT_SOURCE_DIR}")

set(get_quickjs_cmake_in ${CMAKE_CURRENT_LIST_DIR}/get_quickjs.cmake.in)
set(get_quickjs_cmake ${CMAKE_CURRENT_BINARY_DIR}/get_quickjs.cmake)

macro(check_include NAME)
  string(TOUPPER "${NAME}" TMP)
  string(REPLACE . _ VARNAME "${TMP}")
  check_include_file("${NAME}" "HAVE_${VARNAME}")
  set(FOUND "not found")
  if(HAVE_${VARNAME})
    list(APPEND CMAKE_EXTRA_INCLUDE_FILES "${NAME}")
    set(FOUND "found")
  endif(HAVE_${VARNAME})
endmacro(check_include NAME)

macro(check_function NAME)
  string(TOUPPER "${NAME}" TMP)
  string(REPLACE . _ VARNAME "${TMP}")
  check_function_exists("${NAME}" "HAVE_${VARNAME}")
  set(FOUND "not found")
endmacro(check_function NAME)

check_include(signal.h)
check_include(unistd.h)
check_include(stdlib.h)
check_include(stdatomic.h)
check_include(fenv.h)
check_include(math.h)

if(HAVE_FENV_H)
  list(APPEND CMAKE_REQUIRED_INCLUDES "fenv.h")
endif(HAVE_FENV_H)
if(HAVE_MATH_H)
  list(APPEND CMAKE_REQUIRED_INCLUDES "math.h")
endif(HAVE_MATH_H)

check_symbol_exists(__dietlibc__ "" HAVE_DIETLIBC)

if(HAVE_DIETLIBC)
  check_symbol_exists(_REDIR_TIME64 "" HAVE__REDIR_TIME64)
  if(NOT HAVE__REDIR_TIME64)
    add_definitions("-D_REDIR_TIME64=0")
  endif(NOT HAVE__REDIR_TIME64)

  # dietlibc's own headers trigger -Wundef (__GNUC, _XOPEN_SOURCE, _POSIX_C_SOURCE), -Wattributes
  # (ctype.h, unistd.h) and macro redefinitions (math.h). A directory given as -isystem wins over
  # the same one given as -I, which makes the compiler treat its headers as system headers.
  # (the standard diet include dir comes first: /opt/diet/include also has a math.h, but without
  # __fpclassifyl)
  foreach(_diet_inc "/usr/include/diet" "${CMAKE_INSTALL_PREFIX}/include" "/opt/diet/include")
    if(EXISTS "${_diet_inc}/stdio.h")
      list(APPEND _diet_isystem "SHELL:-isystem ${_diet_inc}")
    endif()
  endforeach()
  list(REMOVE_DUPLICATES _diet_isystem)
  add_compile_options(${_diet_isystem})
  add_compile_options(-Wno-undef -Wno-attributes)

endif(HAVE_DIETLIBC)

check_symbol_exists(NAN math.h HAVE_NAN)
if(NOT HAVE_NAN)
  add_definitions("-DNAN=__builtin_nan(\"\")")
endif(NOT HAVE_NAN)

check_symbol_exists(INFINITY math.h HAVE_INFINITY)
if(NOT HAVE_INFINITY)
  add_definitions("-DINFINITY=__builtin_inf()")
endif(NOT HAVE_INFINITY)

# check_function_exists(trunc HAVE_TRUNC) if(NOT HAVE_TRUNC) add_definitions("-D\"trunc(x)=__builtin_trunc(x)\"")
# endif(NOT HAVE_TRUNC)

set(HAVE_VARIABLES)

macro(check_builtin NAME VAR)
  set(RESULT "${${VAR}}")
  if(RESULT STREQUAL "")
    set(SOURCE "int main() { void *ptr;  ptr = &${NAME}; return ptr != 0; }")
    set(C_SOURCE "${CMAKE_CURRENT_BINARY_DIR}/try-${NAME}.c")
    file(WRITE "${C_SOURCE}" "${SOURCE}")
    try_compile(
      RESULT "${CMAKE_CURRENT_BINARY_DIR}"
      "${C_SOURCE}"
      OUTPUT_VARIABLE OUTPUT
      LINK_OPTIONS -c
      LINK_LIBRARIES "${ARGN}")

    if(NOT RESULT)
      set(RESULT FALSE)
    endif(NOT RESULT)
  endif(RESULT STREQUAL "")
  if(RESULT)
    set(MSG found)
  else(RESULT)
    set(MSG missing)
  endif(RESULT)
  set("${VAR}"
      "${RESULT}"
      PARENT_SCOPE)

endmacro(
  check_builtin
  NAME
  VAR)

function(check_func NAME)
  string(TOUPPER "${NAME}" UNAME)
  # set(BUILTIN ${ARGN})
  if(NOT BUILTIN)
    set(BUILTIN "__builtin_${NAME}")
  endif(NOT BUILTIN)
  if(ARGN)
    set(LIB "${ARGN}")
  endif(ARGN)
  if(LIB)
    check_library_exists("${LIB}" "${NAME}" "" RESULT)
  else(LIB)
    check_function_exists(${NAME} RESULT)
  endif(LIB)
  set("HAVE_${UNAME}"
      "${RESULT}"
      PARENT_SCOPE)

  if(NOT RESULT)
    check_builtin("${BUILTIN}" B_RESULT)
    set("HAVE_${BUILTIN}"
        "${B_RESULT}"
        PARENT_SCOPE)
    if(B_RESULT)
      # add_definitions("-D${NAME}(x...)=${BUILTIN}(x)")
    endif(B_RESULT)
  endif(NOT RESULT)
  if(RESULT)
    list(APPEND HAVE_VARIABLES HAVE_${UNAME})
    set(HAVE_VARIABLES
        "${HAVE_VARIABLES}"
        PARENT_SCOPE)
  endif(RESULT)
endfunction(check_func NAME)

set(MATH_FUNCS
    acos
    acosh
    asin
    asinh
    atan
    atan2
    atanh
    cbrt
    ceil
    cos
    cosh
    exp
    expm1
    fabs
    fesetround
    floor
    fmax
    fmin
    fmod
    hypot
    isfinite
    log
    log10
    log1p
    log2
    lrint
    pow
    round
    sin
    sinh
    sqrt
    tan
    tanh
    trunc)
foreach(MATH_FUNC ${MATH_FUNCS})
  check_func(${MATH_FUNC} ${LIBM})
endforeach(MATH_FUNC ${MATH_FUNCS})

set(SEPARATOR " | ")

check_symbol_exists(FE_DOWNWARD fenv.h HAVE_FE_DOWNWARD)
if(NOT HAVE_FE_DOWNWARD)
  add_definitions(-DFE_DOWNWARD=0x400)
endif(NOT HAVE_FE_DOWNWARD)

check_symbol_exists(FE_UPWARD fenv.h HAVE_FE_UPWARD)
if(NOT HAVE_FE_UPWARD)
  add_definitions(-DFE_UPWARD=0x800)
endif(NOT HAVE_FE_UPWARD)

if(NOT HAVE_STDATOMIC_H)
  add_definitions(-DNO_STDATOMIC_H=1)
endif(NOT HAVE_STDATOMIC_H)

# list(JOIN CMAKE_EXTRA_INCLUDE_FILES " " EXTRA_INCLUDE_FILES)
string(REPLACE ";" " " EXTRA_INCLUDE_FILES "${CMAKE_EXTRA_INCLUDE_FILES}")

if(HAVE_SIGNAL_H)
  list(APPEND CMAKE_EXTRA_INCLUDE_FILES "signal.h")
endif(HAVE_SIGNAL_H)

set(CMAKE_REQUIRED_DEFINITIONS "-D_GNU_SOURCE")

check_function_exists(environ HAVE_ENVIRON)
check_symbol_exists(environ unistd.h HAVE_ENVIRON_UNISTD)

#[[check_function(pclose)
check_function(popen)
check_function(tmpfile)
check_function(utimes)
check_function(fork)
check_function(setuid)
check_function(setgid)
check_function(execve)
check_function(waitpid)
check_function(pipe)]]

if(HAVE_ENVIRON AND NOT HAVE_ENVIRON_UNISTD)

endif(HAVE_ENVIRON AND NOT HAVE_ENVIRON_UNISTD)

check_include_def(malloc.h)
check_function_exists(malloc_usable_size HAVE_MALLOC_USABLE_SIZE)

if(NOT HAVE_MALLOC_USABLE_SIZE)
  check_symbol_exists(malloc_usable_size "" HAVE_MALLOC_USABLE_SIZE_DEFINITION)
endif(NOT HAVE_MALLOC_USABLE_SIZE)

if(HAVE_MALLOC_USABLE_SIZE OR HAVE_MALLOC_USABLE_SIZE_DEFINITION)
  # add_definitions(-DHAVE_MALLOC_USABLE_SIZE=1)
else(HAVE_MALLOC_USABLE_SIZE OR HAVE_MALLOC_USABLE_SIZE_DEFINITION)
  add_definitions(-DDONT_HAVE_MALLOC_USABLE_SIZE=1)
endif(HAVE_MALLOC_USABLE_SIZE OR HAVE_MALLOC_USABLE_SIZE_DEFINITION)

if(MSYS OR CYGWIN)
  add_definitions(-DDONT_HAVE_MALLOC_USABLE_SIZE=1)
endif()

probe_flags("-Wchar-subscripts;-Wundef;-Wuninitialized;-Wwrite-strings" CMAKE_C_FLAGS)

# dietlibc and musl: silence what the libc headers and the bundled third-party
# code (libwebsockets, libffi) trigger, and qjsc's path buffers
if(DIET OR HAVE_DIETLIBC OR SYSTEM_NAME MATCHES "musl" OR CMAKE_C_COMPILER MATCHES "musl")
  probe_flags("-Wno-format-truncation;-Wno-discarded-qualifiers;-Wno-sign-conversion;-Wno-deprecated-declarations" CMAKE_C_FLAGS)
endif()

probe_flags(
  "-Wall;-Wno-array-bounds;-Wno-missing-field-initializers;-Wno-sign-compare;-Wno-unused;-Wno-format-truncation"
  CMAKE_C_FLAGS_DEBUG)

if("${CMAKE_BUILD_TYPE}" STREQUAL "Debug" OR "${CMAKE_BUILD_TYPE}" STREQUAL "RelWithDebInfo")
  probe_flag("-ggdb" HAVE_DEBUG_GDB_FLAG CMAKE_C_FLAGS_DEBUG)
endif("${CMAKE_BUILD_TYPE}" STREQUAL "Debug" OR "${CMAKE_BUILD_TYPE}" STREQUAL "RelWithDebInfo")

if("${CMAKE_BUILD_TYPE}" STREQUAL "Debug")
  if(ANDROID)
    probe_flag("-O1" HAVE_OPT_NONE_FLAG OPT_NONE_FLAG)
  else(ANDROID)
    probe_flag("-O0" HAVE_OPT_NONE_FLAG OPT_NONE_FLAG)
  endif(ANDROID)
  # append_vars(${OPT_NONE_FLAG} CMAKE_C_FLAGS_DEBUG)
endif("${CMAKE_BUILD_TYPE}" STREQUAL "Debug")

probe_flag("-flto" HAVE_LTO_FLAG)
if(HAVE_LTO_FLAG)
  set(CONFIG_LTO
      TRUE
      CACHE BOOL "Define if your compiler supports link-time optimization")
  option(ENABLE_LTO "Enable link-time optimization" OFF)
endif(HAVE_LTO_FLAG)

if(CONFIG_LTO)
  add_definitions(-DCONFIG_LTO)
endif(CONFIG_LTO)

if(ENABLE_LTO)
  # append_vars("-flto" CMAKE_C_FLAGS CMAKE_EXE_LINKER_FLAGS)
  set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -flto")
  set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} -flto")
endif(ENABLE_LTO)

# CONFIG_* switches mirroring the Makefile. CONFIG_PREFIX is CMAKE_INSTALL_PREFIX and CONFIG_SHARED_LIBS is
# BUILD_SHARED_LIBS; CONFIG_WIN32/DARWIN/FREEBSD are derived from the target platform.
option(CONFIG_WERROR "Consider warnings as errors (for development)" OFF)
option(CONFIG_M32 "Force 32 bit build on x86_64" OFF)
option(CONFIG_COSMO "Cosmopolitan build (use with the cosmocc toolchain)" OFF)
option(CONFIG_PROFILE "Use the gprof profiler" OFF)
option(CONFIG_ASAN "Use address sanitizer" OFF)
option(CONFIG_MSAN "Use memory sanitizer" OFF)
option(CONFIG_UBSAN "Use UB sanitizer" OFF)
option(CONFIG_TSAN "Use thread sanitizer" OFF)

if(WIN32 OR MINGW OR MSYS OR CYGWIN)
  set(CONFIG_WIN32 TRUE)
endif(WIN32 OR MINGW OR MSYS OR CYGWIN)
if(APPLE)
  set(CONFIG_DARWIN TRUE)
endif(APPLE)
if(CMAKE_SYSTEM_NAME STREQUAL "FreeBSD")
  set(CONFIG_FREEBSD TRUE)
  set(CONFIG_LTO FALSE)
endif(CMAKE_SYSTEM_NAME STREQUAL "FreeBSD")

if(CONFIG_COSMO)
  set(CONFIG_LTO FALSE)
  set(ENABLE_LTO FALSE)
  set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} -s") # better to strip by default
endif(CONFIG_COSMO)

add_compile_options(-fwrapv) # ensure that signed overflows behave as expected

if(CONFIG_M32)
  add_compile_options(-msse2 -mfpmath=sse) # use SSE math for correct FP rounding
  if(NOT CONFIG_WIN32)
    add_compile_options(-m32)
    set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} -m32")
    set(CMAKE_SHARED_LINKER_FLAGS "${CMAKE_SHARED_LINKER_FLAGS} -m32")
  endif(NOT CONFIG_WIN32)
endif(CONFIG_M32)

if(CONFIG_WERROR)
  add_compile_options(-Werror)
endif(CONFIG_WERROR)

if(CONFIG_PROFILE)
  add_compile_options(-p)
  set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} -p")
endif(CONFIG_PROFILE)

foreach(san ASAN:address MSAN:memory UBSAN:undefined TSAN:thread)
  string(REPLACE ":" ";" san "${san}")
  list(GET san 0 san_opt)
  list(GET san 1 san_name)
  if(CONFIG_${san_opt})
    add_compile_options(-fsanitize=${san_name} -fno-omit-frame-pointer)
    set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} -fsanitize=${san_name} -fno-omit-frame-pointer")
    set(CMAKE_SHARED_LINKER_FLAGS "${CMAKE_SHARED_LINKER_FLAGS} -fsanitize=${san_name} -fno-omit-frame-pointer")
  endif(CONFIG_${san_opt})
endforeach(san)

if(WASI OR WASM)
  set(SIZEOF_SIGHANDLER_T 4)
  set(HAVE_SIZEOF_SIGHANDLER_T TRUE)
endif(WASI OR WASM)

if(NOT HAVE_SIZEOF_SIGHANDLER_T)
  check_type_size(sighandler_t SIZEOF_SIGHANDLER_T)
  if(HAVE_SIZEOF_SIGHANDLER_T)

  else(HAVE_SIZEOF_SIGHANDLER_T)
    check_type_size(__sighandler_t SIZEOF___SIGHANDLER_T)
    if(HAVE_SIZEOF___SIGHANDLER_T)
      add_definitions(-Dsighandler_t=__sighandler_t)
    endif(HAVE_SIZEOF___SIGHANDLER_T)
  endif(HAVE_SIZEOF_SIGHANDLER_T)
endif(NOT HAVE_SIZEOF_SIGHANDLER_T)

check_function_def(poll)
check_include_def(sys/poll.h)
check_include_def(dlfcn.h)
check_include_def(stdatomic.h)
check_include_def(alloca.h)
# check_include_def(malloc.h)
check_library_exists(pthread pthread_create "${CMAKE_LIBRARY_PATH}" PTHREADS)

# include(CheckSymbolExists) check_symbol_exists(alloca "" ALLOCA_EXISTS)
check_library_exists(pthread pthread_create "" HAVE_LIBPTHREAD)
if(HAVE_LIBPTHREAD)
  set(THRD_LIBRARY
      pthread
      CACHE STRING "threading library")
endif(HAVE_LIBPTHREAD)

try_code(test-alloca.c "#include <alloca.h>
#include <stdio.h>
int main() { void* p; if((p = alloca(1024)))  printf(\"OK\"); fflush(stdout); }" ALLOCA_EXISTS TEST_ALLOCA_OUT "" "")
try_code(
  test-stdatomic.c
  "#include <stdio.h>\n#include <threads.h>\n#include <stdatomic.h>\n \natomic_int acnt;\nint cnt;\n \nint f(void* thr_data)\n{\n    for(int n = 0; n < 1000; ++n) {\n        atomic_fetch_add_explicit(&acnt, 1, memory_order_relaxed); // atomic\n        ++cnt; // undefined behavior, in practice some updates missed\n    }\n    return 0;\n}\n \nint main(void)\n{\n    thrd_t thr[10];\n    for(int n = 0; n < 10; ++n)\n        thrd_create(&thr[n], f, NULL);\n    for(int n = 0; n < 10; ++n)\n        thrd_join(thr[n], NULL);\n \n    printf(\"The atomic counter is %u\\n\", acnt);\n    printf(\"The non-atomic counter is %u\\n\", cnt);\n}"
  ATOMIC_EXISTS
  TEST_ATOMIC_OUT
  "${THRD_LIBRARY}"
  "")

if(NOT ALLOCA_EXISTS)
  if(NOT CYGWIN)
    if(NOT MSYS)
      if(MINGW OR MSVC)
        set(ALLOCA_EXISTS TRUE)
      endif(MINGW OR MSVC)
    endif(NOT MSYS)
  endif(NOT CYGWIN)
endif(NOT ALLOCA_EXISTS)
if(ALLOCA_EXISTS)
  add_definitions(-DHAVE_ALLOCA)
endif(ALLOCA_EXISTS)

if(NOT "${ALLOCA_EXISTS}")
  message(STATUS "Platform does not support alloca")
endif()

if(WIN32 OR MINGW)

  check_include_def(winsock2.h)

  if(HAVE_WINSOCK2_H)
    include(CheckTypeSize)

    set(CMAKE_EXTRA_INCLUDE_FILES winsock2.h)

    check_type_size(SOCKET SOCKET_SIZE)
    check_type_size("WSAPOLLFD" WSAPOLLFD_SIZE)

    unset(CMAKE_EXTRA_INCLUDE_FILES)

  endif(HAVE_WINSOCK2_H)

  check_include_def(process.h)

endif(WIN32 OR MINGW)

if(PTHREADS
   AND HAVE_STDATOMIC_H
   AND NOT (WASI OR EMSCRIPTEN))
  set(USE_WORKER ON)
endif(
  PTHREADS
  AND HAVE_STDATOMIC_H
  AND NOT (WASI OR EMSCRIPTEN))

if("${CMAKE_BUILD_TYPE}" STREQUAL "Debug")
  option(USE_EFENCE "Enable electric fence" OFF)
  if(USE_EFENCE)
    check_library_exists(efence malloc /usr/lib HAVE_EFENCE)
  endif(USE_EFENCE)
endif("${CMAKE_BUILD_TYPE}" STREQUAL "Debug")

if(HAVE_EFENCE)
  set(ELECTRICFENCE_LIBRARY efence)
else(HAVE_EFENCE)
  set(ELECTRICFENCE_LIBRARY)
endif(HAVE_EFENCE)

string(REPLACE "-O3" "-O2" CMAKE_C_FLAGS_RELEASE "${CMAKE_C_FLAGS_RELEASE}")
string(REPLACE "-O3" "-O2" CMAKE_C_FLAGS_RELWITHDEBINFO "${CMAKE_C_FLAGS_RELWITHDEBINFO}")
string(REPLACE "-O3" "-Os" CMAKE_C_FLAGS_MINSIZEREL "${CMAKE_C_FLAGS_MINSIZEREL}")

if(NOT WIN32)
  if(NOT MINGW)
    if(UNIX)
      probe_flag("-rdynamic" HAVE_LINK_RDYNAMIC_FLAG LINK_EXPORT)
    endif(UNIX)
  endif(NOT MINGW)
endif(NOT WIN32)
# message("LINK_EXPORT = ${LINK_EXPORT}")
#[[
probe_flag("-Wno-sign-compare" HAVE_WARN_NO_SIGN_COMPARE_FLAG CMAKE_C_FLAGS)
probe_flag("-Wno-missing-field-initializers" HAVE_WARN_NO_MISSING_FIELD_INITIALIZERS_FLAG CMAKE_C_FLAGS)
probe_flag("-Wno-unused-parameter" HAVE_WARN_NO_UNUSED_PARAMETER_FLAG CMAKE_C_FLAGS)
probe_flag("-Wno-array-bounds" HAVE_WARN_NO_ARRAY_BOUNDS_FLAG CMAKE_C_FLAGS)
probe_flag("-Wno-format-truncation" HAVE_WARN_NO_FORMAT_TRUNCATION_FLAG CMAKE_C_FLAGS)
probe_flag("-Wno-discarded-qualifiers" HAVE_WARN_NO_DISCARDED_QUALIFIERS_FLAG CMAKE_C_FLAGS)
]]
option(BUILD_QJSC "Build quickjs compiler" ON)

if(${SYSTEM_NAME} MATCHES wasi
   OR WASI
   OR EMSCRIPTEN)
  set(BUILD_QJSC OFF)
endif(
  ${SYSTEM_NAME} MATCHES wasi
  OR WASI
  OR EMSCRIPTEN)

if(CONFIG_DLFCN AND NOT LINK_STATIC)
  if(LIBDL)
    link_libraries(${LIBDL})
  endif(LIBDL)
else(CONFIG_DLFCN AND NOT LINK_STATIC)
  if(LIBDL)
    unset(LIBDL)
    unset(LIBDL CACHE)
  endif(LIBDL)
endif(CONFIG_DLFCN AND NOT LINK_STATIC)

if(CMAKE_CROSSCOMPILING OR NOT BUILD_QJSC)
  set(QJS "qjsc")
  set(QJS_DEPS)
  set(QJSC
      "qjsc"
      CACHE STRING "QuickJS compiler")
  set(QJSC_DEPS)
else(CMAKE_CROSSCOMPILING OR NOT BUILD_QJSC)
  set(QJS "${CMAKE_CURRENT_BINARY_DIR}/qjs")
  set(QJS_DEPS qjs)
  set(QJSC
      "${CMAKE_CURRENT_BINARY_DIR}/qjsc"
      CACHE STRING "QuickJS compiler")
  set(QJSC_DEPS qjsc)
endif(CMAKE_CROSSCOMPILING OR NOT BUILD_QJSC)

add_custom_command(
  OUTPUT repl.c
  COMMAND "${QJSC}" -c -o ./repl.c -m ${CMAKE_CURRENT_SOURCE_DIR}/repl.js
  DEPENDS ${QJSC_DEPS}
  WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
  COMMENT "Generate from repl.js using qjs compiler" SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/repl.js)

if(EXISTS qjscalc.js)
  add_custom_command(
    OUTPUT qjscalc.c
    COMMAND "${QJSC}" -fbignum -c -o ./qjscalc.c -m ${CMAKE_CURRENT_SOURCE_DIR}/qjscalc.js
    DEPENDS ${QJSC_DEPS}
    WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
    COMMENT "Generate from qjscalc.js using qjs compiler" SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/qjscalc.js)
endif(EXISTS qjscalc.js)

add_custom_target(
  hello.c
  COMMAND "${QJSC}" -e -o ${CMAKE_CURRENT_BINARY_DIR}/hello.c -m ${CMAKE_CURRENT_SOURCE_DIR}/examples/hello.js
  DEPENDS ${QJSC_DEPS}
  WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
  COMMENT "Generate from hello.js using qjs compiler"
  SOURCES examples/hello.js)

configure_file(${get_quickjs_cmake_in} ${get_quickjs_cmake} @ONLY)

# set(QUICKJS_INSTALL_PREFIX  "${CMAKE_INSTALL_PREFIX}")
set(QUICKJS_PREFIX
    "${QUICKJS_PREFIX}"
    CACHE PATH "QuickJS installation prefix")

configure_file(quickjs-config.cmake.in ${CMAKE_CURRENT_BINARY_DIR}/quickjs-config.h)

if(BUILD_STATIC_LIBS)
  add_library(${A_NAME} STATIC ${QUICKJS_SOURCES} ${QUICKJS_SOURCES_DEBUGGER})
  set(LIB_TARGETS ${A_NAME})
  target_compile_definitions(
    ${A_NAME} PRIVATE _GNU_SOURCE=1 BUILD_QUICKJS=1 HAVE_QUICKJS_CONFIG_H=1 QUICKJS_PREFIX="${QUICKJS_PREFIX}"
                      HOST_SYSTEM_NAME="${HOST_SYSTEM_NAME}")
  target_include_directories(${A_NAME} PUBLIC ${QUICKJS_SOURCES_ROOT})
  set_target_properties(${A_NAME} PROPERTIES OUTPUT_NAME ${PROJECT_NAME})
  if(NOT BUILD_SHARED_LIBS)
    set_target_properties(${A_NAME} PROPERTIES POSITION_INDEPENDENT_CODE TRUE)
  endif(NOT BUILD_SHARED_LIBS)
  target_link_libraries(${A_NAME} PUBLIC ${LIBDL} ${LIBM} ${LIBPTHREAD} ${SOCKET_LIBRARIES})
endif(BUILD_STATIC_LIBS)

# message("target_link_libraries ${A_NAME} PRIVATE ${LIBM} ${LIBPTHREAD}")

if(BUILD_SHARED_LIBS AND SUPPORT_SHARED_LIBS)
  add_library(${SO_NAME} SHARED ${QUICKJS_SOURCES} ${QUICKJS_INCLUDES} ${QUICKJS_SOURCES_DEBUGGER})
  set(LIB_TARGETS ${LIB_TARGETS} ${SO_NAME})
  target_compile_definitions(${SO_NAME} PRIVATE _GNU_SOURCE=1 BUILD_QUICKJS=1 HAVE_QUICKJS_CONFIG_H=1
                                                QUICKJS_PREFIX="${QUICKJS_PREFIX}" SYSTEM_NAME="${SYSTEM_NAME}")
  target_include_directories(${SO_NAME} PUBLIC ${QUICKJS_SOURCES_ROOT})
  if(MSYS)
    set(SO_PREFIX "msys-")
  else()
    set(SO_PREFIX "lib")
  endif()

  set_target_properties(
    ${SO_NAME}
    PROPERTIES SOVERSION "${QUICKJS_SOVERSION}"
               PREFIX "${SO_PREFIX}"
               OUTPUT_NAME ${PROJECT_NAME}
               RPATH "${QUICKJS_PREFIX}/${QUICKJS_LIBRARY_DIR}"
               INSTALL_RPATH "${QUICKJS_PREFIX}/${QUICKJS_LIBRARY_DIR}")

  if("${CMAKE_SHARED_LIBRARY_SUFFIX}" MATCHES ".so")
    set(SOSUFFIX "${CMAKE_SHARED_LIBRARY_SUFFIX}.${QUICKJS_SOVERSION}")
  else("${CMAKE_SHARED_LIBRARY_SUFFIX}" MATCHES ".so")
    set(SOSUFFIX "-${QUICKJS_SOVERSION}${CMAKE_SHARED_LIBRARY_SUFFIX}")
  endif("${CMAKE_SHARED_LIBRARY_SUFFIX}" MATCHES ".so")
  # set_target_properties(${SO_NAME} PROPERTIES SUFFIX "${SOSUFFIX}")

  target_link_libraries(${SO_NAME} PUBLIC ${LIBDL} ${LIBM} ${LIBPTHREAD} ${SOCKET_LIBRARIES})
else(BUILD_SHARED_LIBS AND SUPPORT_SHARED_LIBS)

endif(BUILD_SHARED_LIBS AND SUPPORT_SHARED_LIBS)

# dump(LIB_TARGETS) dump(SYSTEM_NAME) dump(HOST_SYSTEM_NAME) dump(DIET)

if(NOT "${CONFIG_SHEXT}" STREQUAL ".dll")
  unset(DLL_TARGETS)
  list(APPEND LIB_TARGETS quickjs)
endif(NOT "${CONFIG_SHEXT}" STREQUAL ".dll")

if(DLL_TARGETS)
  get_target_property(SO_OUTPUT ${SO_NAME} OUTPUT_NAME)
  get_target_property(SO_PREFIX ${SO_NAME} PREFIX)

  set(SHARED_LIBRARY_NAME "${SO_PREFIX}${SO_OUTPUT}${CONFIG_SHEXT}")
  set(STATIC_LIBRARY_NAME "lib${SO_OUTPUT}.a")

  if("${CONFIG_SHEXT}" STREQUAL ".dll")
    # the real file name carries the SOVERSION (msys-quickjs-1.4.dll)
    install(FILES $<TARGET_FILE:${SO_NAME}> DESTINATION bin)
    install(FILES ${CMAKE_CURRENT_BINARY_DIR}/${STATIC_LIBRARY_NAME} DESTINATION lib)

    if(NOT "${CMAKE_IMPORT_LIBRARY_SUFFIX}" STREQUAL "")
      set(IMPORT_LIBRARY_NAME "lib${SO_OUTPUT}${CMAKE_IMPORT_LIBRARY_SUFFIX}")

      install(FILES ${CMAKE_CURRENT_BINARY_DIR}/${IMPORT_LIBRARY_NAME} DESTINATION lib)
    endif(NOT "${CMAKE_IMPORT_LIBRARY_SUFFIX}" STREQUAL "")

  elseif("${CONFIG_SHEXT}" STREQUAL ".dll")

    install(
      TARGETS ${LIB_TARGETS}
      ARCHIVE DESTINATION ${QUICKJS_LIBRARY_DIR}
      LIBRARY DESTINATION ${QUICKJS_LIBRARY_DIR}
      RUNTIME DESTINATION ${QUICKJS_LIBRARY_DIR})

  endif("${CONFIG_SHEXT}" STREQUAL ".dll")

else(DLL_TARGETS)
  if(LIB_TARGETS)
    install(
      TARGETS ${LIB_TARGETS}
      ARCHIVE DESTINATION ${QUICKJS_LIBRARY_DIR}
      LIBRARY DESTINATION ${QUICKJS_LIBRARY_DIR}
      RUNTIME DESTINATION ${QUICKJS_LIBRARY_DIR})
  endif(LIB_TARGETS)
endif(DLL_TARGETS)

if(NOT CMAKE_INSTALL_INCLUDEDIR)
  set(CMAKE_INSTALL_INCLUDEDIR include)
endif(NOT CMAKE_INSTALL_INCLUDEDIR)

install(FILES ${QUICKJS_INCLUDES} ${CMAKE_CURRENT_BINARY_DIR}/quickjs-config.h
        DESTINATION ${QUICKJS_PREFIX}/${CMAKE_INSTALL_INCLUDEDIR}/quickjs)

file(GLOB CMAKE_SCRIPTS cmake/*QuickJS*)
install(FILES ${CMAKE_SCRIPTS} DESTINATION ${QUICKJS_PREFIX}/lib/cmake)

if(EMSCRIPTEN AND EMSCRIPTEN_BUILD_REPL_HTML)
  add_executable(qjs cmake/emscripten/qjs-repl-wasm.c)
else(EMSCRIPTEN AND EMSCRIPTEN_BUILD_REPL_HTML)
  set(QJS_SOURCES qjs.c)
  if(EXISTS qjscalc.js)
    set(QJS_SOURCES ${QJS_SOURCES} ${CMAKE_CURRENT_BINARY_DIR}/qjscalc.c)
  endif(EXISTS qjscalc.js)
  set(QJS_SOURCES ${QJS_SOURCES} ${CMAKE_CURRENT_BINARY_DIR}/repl.c)
  add_executable(qjs ${QJS_SOURCES})
endif(EMSCRIPTEN AND EMSCRIPTEN_BUILD_REPL_HTML)

target_link_libraries(qjs ${QUICKJS_LIBRARY} ${LIBPTHREAD} ${LIBM} ${SOCKET_LIBRARIES})
set_target_properties(qjs PROPERTIES LINK_OPTIONS "${LINK_EXPORT}")
if(BUILD_SHARED_LIBS)
  set_target_properties(qjs PROPERTIES RPATH "${QUICKJS_PREFIX}/${QUICKJS_LIBRARY_DIR}"
                                       INSTALL_RPATH "${QUICKJS_PREFIX}/${QUICKJS_LIBRARY_DIR}")
endif(BUILD_SHARED_LIBS)

target_compile_definitions(qjs PRIVATE _GNU_SOURCE=1 BUILD_QUICKJS=1 HAVE_QUICKJS_CONFIG_H=1
                                       QUICKJS_PREFIX="${QUICKJS_PREFIX}")

if(WASI OR EMSCRIPTEN)
  set(BUILD_QJSC
      FALSE
      CACHE BOOL "Build qjsc")
endif(WASI OR EMSCRIPTEN)

# dump(LIBPTHREAD)

if(BUILD_QJSC)
  add_executable(qjsc qjsc.c # ${QUICKJS_SOURCES} ${QUICKJS_SOURCES_DEBUGGER}
  )
  target_link_libraries(qjsc ${QUICKJS_LIBRARY} ${LIBM} ${LIBPTHREAD} ${SOCKET_LIBRARIES})
  if(BUILD_SHARED_LIBS)
    set_target_properties(qjsc PROPERTIES RPATH "${QUICKJS_PREFIX}/${QUICKJS_LIBRARY_DIR}"
                                          INSTALL_RPATH "${QUICKJS_PREFIX}/${QUICKJS_LIBRARY_DIR}")
  endif(BUILD_SHARED_LIBS)

  target_compile_definitions(qjsc PRIVATE QUICKJS_PREFIX="${QUICKJS_PREFIX}" CONFIG_CC="${CMAKE_C_COMPILER}"
                                          _GNU_SOURCE=1 BUILD_QUICKJS=1 HAVE_QUICKJS_CONFIG_H=1)
  install(TARGETS qjsc DESTINATION ${QUICKJS_PREFIX}/bin)
endif(BUILD_QJSC)

install(TARGETS qjs DESTINATION ${QUICKJS_BINARY_DIR})

if(EXISTS qjscalc.js)
  install(CODE "execute_process(COMMAND ${CMAKE_COMMAND} -E create_symlink qjs ${CMAKE_INSTALL_PREFIX}/bin/qjscalc)")
endif(EXISTS qjscalc.js)

add_custom_target(.ctags COMMAND ctags -R ${CMAKE_CURRENT_SOURCE_DIR})

set(QUICKJS_INCLUDE_DIR ${CMAKE_CURRENT_SOURCE_DIR})

include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/QuickJSModule.cmake)

set(MODULE_SUBDIRS "")
add_quickjs_modules_subdirs(
  GLFW
  NanoVG
  ImGui:OFF
  FFI
  LWS
  Modules
  OpenCV:OFF
  Sound:OFF
  RGFW:OFF
  ORT:OFF
  Debugger:${QUICKJS_DEBUGGER})

get_property(FLAGS_OK GLOBAL PROPERTY QJS_FLAGS_OK)
get_property(FLAGS_FAIL GLOBAL PROPERTY QJS_FLAGS_FAIL)
list(REMOVE_DUPLICATES FLAGS_OK)
list(REMOVE_DUPLICATES CMAKE_EXTRA_INCLUDE_FILES)
string(REPLACE ";" " " EXTRA_INCLUDE_FILES "${CMAKE_EXTRA_INCLUDE_FILES}")
separate_arguments(SUMMARY_C_FLAGS UNIX_COMMAND "${CMAKE_C_FLAGS}")
list(REMOVE_DUPLICATES SUMMARY_C_FLAGS)
string(REPLACE ";" " " SUMMARY_C_FLAGS "${SUMMARY_C_FLAGS}")
if(BUILD_SHARED_LIBS AND SUPPORT_SHARED_LIBS)
  set(LIBRARY_KIND "shared (rpath ${QUICKJS_PREFIX}/${QUICKJS_LIBRARY_DIR})")
else()
  set(LIBRARY_KIND "static")
endif()
if(QUICKJS_DEBUGGER)
  set(DEBUGGER_STATE "enabled")
endif()
if(CONFIG_FIND_MODULE)
  set(FIND_MODULE_STATE "enabled")
endif()
if(ENABLE_LTO)
  set(LTO_STATE "enabled")
elseif(HAVE_LTO_FLAG)
  set(LTO_STATE "supported, off (-DENABLE_LTO=ON)")
endif()

message_table(
  "Build"
  "library"
  "${LIBRARY_KIND}"
  "debugger"
  "${DEBUGGER_STATE}"
  "find-module"
  "${FIND_MODULE_STATE}"
  "LTO"
  "${LTO_STATE}"
  "libdl"
  "${LIBDL}"
  "headers"
  "${EXTRA_INCLUDE_FILES}"
  "C flags"
  "${SUMMARY_C_FLAGS}"
  "unsupported"
  "${FLAGS_FAIL}")

set(QUICKJS_PREFIX
    "${CMAKE_INSTALL_PREFIX}"
    CACHE PATH "QuickJS install directory")
set(QUICKJS_SOURCES_ROOT
    "${CMAKE_CURRENT_SOURCE_DIR}"
    CACHE PATH "QuickJS source directory")

option(QUICKJS_VERBOSE_MODULES "Show the configure output of each module" OFF)

foreach(MODULE_SUBDIR ${MODULE_SUBDIRS})
  # qjs-<name> -> QJS_<NAME>_DIR (in-tree, sibling or cloned)
  string(REGEX REPLACE "^qjs-" "" MODULE_NAME "${MODULE_SUBDIR}")
  string(TOUPPER "${MODULE_NAME}" MODULE_NAME)
  set(MODULE_SRCDIR "${QJS_${MODULE_NAME}_DIR}")
  if(EXISTS ${MODULE_SRCDIR}/CMakeLists.txt)
    if(QUICKJS_VERBOSE_MODULES)
      add_subdirectory(${MODULE_SRCDIR} ${CMAKE_CURRENT_BINARY_DIR}/${MODULE_SUBDIR})
    else(QUICKJS_VERBOSE_MODULES)
      # Only warnings and errors from the modules; progress is one line each.
      message(STATUS "Module ${MODULE_SUBDIR}")
      set(MODULE_LOG_LEVEL_SAVED "${CMAKE_MESSAGE_LOG_LEVEL}")
      # message_table() and dep_summary() print their summaries through this quiet level, but
      # not when the user asked for a quiet configure (--log-level=WARNING or lower)
      if("${MODULE_LOG_LEVEL_SAVED}" STREQUAL "" OR "${MODULE_LOG_LEVEL_SAVED}" MATCHES "^(STATUS|VERBOSE|DEBUG|TRACE)$")
        set(QUICKJS_MODULE_QUIET TRUE)
      endif()
      set(CMAKE_MESSAGE_LOG_LEVEL WARNING)
      add_subdirectory(${MODULE_SRCDIR} ${CMAKE_CURRENT_BINARY_DIR}/${MODULE_SUBDIR})
      set(CMAKE_MESSAGE_LOG_LEVEL "${MODULE_LOG_LEVEL_SAVED}")
      unset(QUICKJS_MODULE_QUIET)
    endif(QUICKJS_VERBOSE_MODULES)
  endif(EXISTS ${MODULE_SRCDIR}/CMakeLists.txt)
endforeach(MODULE_SUBDIR ${MODULE_SUBDIRS})

file(
  WRITE "${CMAKE_CURRENT_BINARY_DIR}/quickjs.pc"
  "prefix=${QUICKJS_PREFIX}\nexec_prefix=\${prefix}\nlibdir=\${exec_prefix}/lib\nincludedir=\${prefix}/include\n\nName: quickjs\nDescription: QuickJS\nVersion: ${QUICKJS_VERSION}\nLibs: -L\${libdir} -lquickjs\nCflags: -I\${includedir}\n"
)

install(FILES "${CMAKE_CURRENT_BINARY_DIR}/quickjs.pc" DESTINATION "${QUICKJS_PREFIX}/lib/pkgconfig")

# documentation: `make doc` builds doc/debugger.html (needs makeinfo) and, when texi2pdf is found and
# a test run of it works, doc/<name>.pdf for every doc/*.texi, all in the build directory.
# BUILD_DOC=ON adds the target to ALL. The PDFs are installed to share/doc/quickjs
option(BUILD_DOC "Build the documentation with the default target" OFF)
find_program(MAKEINFO makeinfo)
find_program(TEXI2PDF texi2pdf)

if(TEXI2PDF AND NOT DEFINED TEXI2PDF_WORKS)
  # texi2pdf needs TeX; a missing or broken installation only shows when it runs
  set(TEXI2PDF_CHECK_DIR "${CMAKE_CURRENT_BINARY_DIR}/CMakeFiles/texi2pdf-check")
  file(MAKE_DIRECTORY "${TEXI2PDF_CHECK_DIR}")
  file(WRITE "${TEXI2PDF_CHECK_DIR}/check.texi" "\\input texinfo\n@setfilename check.info\n@settitle check\n@node Top\n@top check\n\nhello\n@bye\n")
  execute_process(
    COMMAND "${TEXI2PDF}" --clean -q -o check.pdf check.texi
    WORKING_DIRECTORY "${TEXI2PDF_CHECK_DIR}"
    RESULT_VARIABLE TEXI2PDF_RESULT
    OUTPUT_QUIET ERROR_QUIET)
  if(TEXI2PDF_RESULT EQUAL 0 AND EXISTS "${TEXI2PDF_CHECK_DIR}/check.pdf")
    set(TEXI2PDF_WORKS TRUE CACHE INTERNAL "texi2pdf produced a PDF from a test document")
  else()
    set(TEXI2PDF_WORKS FALSE CACHE INTERNAL "texi2pdf produced a PDF from a test document")
    message(STATUS "texi2pdf found but does not work (${TEXI2PDF_RESULT}): no PDF documentation")
  endif()
endif()

if(MAKEINFO OR TEXI2PDF_WORKS)
  set(DOC_DIR "${CMAKE_CURRENT_BINARY_DIR}/doc")
  set(DOC_OUTPUTS)
  set(DOC_PDFS)
  file(READ "${CMAKE_CURRENT_SOURCE_DIR}/VERSION" DOC_VERSION)
  string(STRIP "${DOC_VERSION}" DOC_VERSION)
  file(MAKE_DIRECTORY "${DOC_DIR}")
  file(WRITE "${DOC_DIR}/version.texi" "@set VERSION ${DOC_VERSION}\n")

  if(MAKEINFO)
    add_custom_command(
      OUTPUT "${DOC_DIR}/debugger.html"
      COMMAND "${MAKEINFO}" --html --no-headers --no-split --number-sections -I "${DOC_DIR}" -o "${DOC_DIR}/debugger.html"
              "${CMAKE_CURRENT_SOURCE_DIR}/doc/debugger.texi"
      DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/doc/debugger.texi" "${DOC_DIR}/version.texi"
      COMMENT "Generating doc/debugger.html")
    list(APPEND DOC_OUTPUTS "${DOC_DIR}/debugger.html")
  endif()

  if(TEXI2PDF_WORKS)
    file(GLOB DOC_TEXI "${CMAKE_CURRENT_SOURCE_DIR}/doc/*.texi")
    foreach(TEXI ${DOC_TEXI})
      get_filename_component(TEXI_NAME "${TEXI}" NAME_WE)
      if(NOT TEXI_NAME STREQUAL "version")
        add_custom_command(
          OUTPUT "${DOC_DIR}/${TEXI_NAME}.pdf"
          COMMAND "${TEXI2PDF}" --clean -q -I "${DOC_DIR}" -o "${DOC_DIR}/${TEXI_NAME}.pdf" "${TEXI}"
          WORKING_DIRECTORY "${DOC_DIR}"
          DEPENDS "${TEXI}" "${DOC_DIR}/version.texi"
          COMMENT "Generating doc/${TEXI_NAME}.pdf")
        list(APPEND DOC_OUTPUTS "${DOC_DIR}/${TEXI_NAME}.pdf")
        list(APPEND DOC_PDFS "${DOC_DIR}/${TEXI_NAME}.pdf")
      endif()
    endforeach()
    # installed when they were built (make doc, or BUILD_DOC=ON); a missing one is skipped
    install(FILES ${DOC_PDFS} DESTINATION share/doc/quickjs OPTIONAL)
  endif()

  if(BUILD_DOC)
    add_custom_target(doc ALL DEPENDS ${DOC_OUTPUTS})
  else()
    add_custom_target(doc DEPENDS ${DOC_OUTPUTS})
  endif()
else()
  message(STATUS "makeinfo not found and no working texi2pdf: target 'doc' not available")
endif()
