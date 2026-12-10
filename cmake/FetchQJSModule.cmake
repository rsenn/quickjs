# Locate or clone the qjs-* module repositories (formerly git submodules).
#
#   qjs_module_option(<Name> <default>)  define MODULE_<NAME>; if it is ON,
#                                        resolve the source directory
#   qjs_module_source_dir(<Name> <var>)  source directory of qjs-<name>
#
# Source directory search order for qjs-<name>:
#   1. ${QJS_<NAME>_SOURCE_DIR}  (user override)
#   2. <source dir>/qjs-<name>   (in-tree checkout or symlink)
#   3. <source dir>/../qjs-<name> (sibling directory)
#   4. otherwise it is cloned to <source dir>/qjs-<name>
# Every candidate must pass a sanity test (qjs_module_check), else it is
# skipped with a warning.
#
# Cache variables:
#   QJS_GIT_BASE_URL        default https://github.com/rsenn
#   QJS_<NAME>_GIT_URL      full URL of one repository
#   QJS_<NAME>_GIT_TAG      branch, tag or commit to clone (default main)

set(QJS_GIT_BASE_URL
    "https://github.com/rsenn"
    CACHE STRING "Base URL the qjs-* module repositories are cloned from")

# files each module must provide (besides CMakeLists.txt)
set(QJS_MODULES_REQUIRED_FILES cmake/Functions.cmake cmake/Checks.cmake cmake/Compat.cmake)

# sets ${OUT} to TRUE if DIR looks like the qjs-<name> project
function(qjs_module_check MOD DIR OUT)
  string(TOLOWER "${MOD}" mod_lower)
  string(TOUPPER "${MOD}" mod_upper)
  set(${OUT} FALSE PARENT_SCOPE)

  if(NOT IS_DIRECTORY "${DIR}" OR NOT EXISTS "${DIR}/CMakeLists.txt")
    return()
  endif()

  foreach(f ${QJS_${mod_upper}_REQUIRED_FILES})
    if(NOT EXISTS "${DIR}/${f}")
      message(WARNING "${DIR} lacks ${f}, not using it as qjs-${mod_lower}")
      return()
    endif()
  endforeach()

  # a git checkout must come from a repository called qjs-<name>
  if(EXISTS "${DIR}/.git")
    find_package(Git QUIET)
    if(GIT_FOUND)
      execute_process(
        COMMAND "${GIT_EXECUTABLE}" -C "${DIR}" remote get-url origin
        OUTPUT_VARIABLE origin
        OUTPUT_STRIP_TRAILING_WHITESPACE
        RESULT_VARIABLE rc
        ERROR_QUIET)
      if(rc EQUAL 0 AND NOT origin MATCHES "qjs-${mod_lower}(\\.git)?/?$")
        message(WARNING "${DIR} has origin '${origin}', not using it as qjs-${mod_lower}")
        return()
      endif()
    endif()
  endif()

  set(${OUT} TRUE PARENT_SCOPE)
endfunction()

function(qjs_module_source_dir MOD OUT)
  string(TOLOWER "${MOD}" mod_lower)
  string(TOUPPER "${MOD}" mod_upper)
  set(name "qjs-${mod_lower}")

  set(candidates "")
  if(QJS_${mod_upper}_SOURCE_DIR)
    list(APPEND candidates "${QJS_${mod_upper}_SOURCE_DIR}")
  endif()
  list(APPEND candidates "${CMAKE_SOURCE_DIR}/${name}" "${CMAKE_SOURCE_DIR}/../${name}")

  foreach(dir ${candidates})
    get_filename_component(dir "${dir}" REALPATH)
    qjs_module_check(${MOD} "${dir}" ok)
    if(ok)
      message(STATUS "Using ${name} from ${dir}")
      set(${OUT} "${dir}" PARENT_SCOPE)
      return()
    endif()
  endforeach()

  find_package(Git QUIET)
  if(NOT GIT_FOUND)
    message(FATAL_ERROR "MODULE_${mod_upper} is ON, ${name} was not found next to this "
                        "source tree and git is missing to clone it")
  endif()

  set(dir "${CMAKE_SOURCE_DIR}/${name}")
  set(url "${QJS_GIT_BASE_URL}/${name}.git")
  if(QJS_${mod_upper}_GIT_URL)
    set(url "${QJS_${mod_upper}_GIT_URL}")
  endif()
  set(tag main)
  if(QJS_${mod_upper}_GIT_TAG)
    set(tag "${QJS_${mod_upper}_GIT_TAG}")
  endif()

  if(EXISTS "${dir}")
    message(FATAL_ERROR "${dir} exists but is not a usable ${name} (see warnings above); "
                        "fix or remove it, or set QJS_${mod_upper}_SOURCE_DIR")
  endif()

  message(STATUS "Cloning ${name} from ${url} (${tag})")
  execute_process(
    COMMAND "${GIT_EXECUTABLE}" clone --recurse-submodules --branch "${tag}" "${url}" "${dir}"
    RESULT_VARIABLE rc
    ERROR_VARIABLE err)
  if(NOT rc EQUAL 0)
    message(FATAL_ERROR "Cloning ${name} failed (${rc}): ${err}\n"
                        "Use -DMODULE_${mod_upper}=OFF, -DQJS_${mod_upper}_GIT_URL=... "
                        "or -DQJS_${mod_upper}_SOURCE_DIR=...")
  endif()

  qjs_module_check(${MOD} "${dir}" ok)
  if(NOT ok)
    message(FATAL_ERROR "${dir} was cloned but is not a usable ${name}")
  endif()
  set(${OUT} "${dir}" PARENT_SCOPE)
endfunction()

# defines MODULE_<NAME> and, when ON, caches QJS_<NAME>_DIR (resolved source dir)
macro(qjs_module_option MOD DEFAULT)
  string(TOUPPER "${MOD}" _qmo_upper)
  option(MODULE_${_qmo_upper} "Enable ${MOD} module" ${DEFAULT})
  if(MODULE_${_qmo_upper} AND NOT QJS_${_qmo_upper}_DIR)
    qjs_module_source_dir(${MOD} _qmo_dir)
    set(QJS_${_qmo_upper}_DIR "${_qmo_dir}" CACHE INTERNAL "Source directory of qjs-${MOD}")
    unset(_qmo_dir)
  endif()
  unset(_qmo_upper)
endmacro()
