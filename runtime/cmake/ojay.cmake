# CMake support for building Jai code with ojay into C projects
# (lib/ojay/cmake/ojay.cmake in an ojay build or install). Either
#
#   find_package(ojay REQUIRED)                       # (-Dojay_DIR=<prefix>/lib/cmake/ojay, or
#                                                     #  <prefix> in CMAKE_PREFIX_PATH)
# or
#   include(<prefix>/lib/ojay/cmake/ojay.cmake)
#
# then
#
#   ojay_target_jai(<target> <file.jai> [ARCH arm32|riscv|x86_64] [OS none|freertos|zephyr]
#                   [COMPILER <ojay-*>] [OPTIONS <ojay options>...])
#
# compiles <file.jai> (and whatever it #loads, which are dependencies too) into
# one object file and adds that to <target>'s sources. The program's
# #program_export procedures are then C functions of the target, and its
# #foreign procedures resolve against what the target links. ARCH picks the
# compiler (default arm32: ojay-arm32); OS is the --os it is compiled for
# (default: OJAY_DEFAULT_OS, which the Zephyr module sets to zephyr, else
# none). OPTIONS default to OJAY_OPTIONS (-O2).
#
# The target links the matching runtime: the imported library
# ojay::rt_<name> for each lib/ojay/libojayrt_<name>.a (ojay::rt_x86_64_hosted,
# ojay::rt_arm32_baremetal, ojay::rt_arm32_freertos, ...), or the file itself.
#
# Sets OJAY_PREFIX, OJAY_LIB (runtime libraries, board linker scripts in
# boards/, RTOS glue in rtos/), OJAY_TOOLS (share/ojay/tools: the board
# runners, regs2jai.py), OJAY_X86_64, OJAY_ARM32, OJAY_RISCV (the compilers
# found) and OJAY_VERSION.

get_filename_component(OJAY_PREFIX "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
set(OJAY_LIB "${OJAY_PREFIX}/lib/ojay")
set(OJAY_MODULES "${OJAY_LIB}/modules")
set(OJAY_TOOLS "${OJAY_PREFIX}/share/ojay/tools")
if(EXISTS "${CMAKE_CURRENT_LIST_DIR}/version.cmake")
  include("${CMAKE_CURRENT_LIST_DIR}/version.cmake")  # (OJAY_VERSION)
endif()

foreach(_arch x86_64 arm32 riscv)
  string(TOUPPER "${_arch}" _ARCH)
  if(NOT OJAY_${_ARCH} OR NOT EXISTS "${OJAY_${_ARCH}}")
    unset(OJAY_${_ARCH} CACHE)
    find_program(OJAY_${_ARCH} ojay-${_arch} HINTS "${OJAY_PREFIX}/bin" NO_DEFAULT_PATH)
  endif()
endforeach()
if(NOT OJAY_X86_64 AND NOT OJAY_ARM32 AND NOT OJAY_RISCV)
  message(FATAL_ERROR "ojay: no ojay compilers in ${OJAY_PREFIX}/bin")
endif()
set(OJAY_OPTIONS "-O2" CACHE STRING "ojay compiler options for ojay_target_jai")

# The runtime libraries as imported targets.
file(GLOB _ojay_runtimes "${OJAY_LIB}/libojayrt_*.a")
foreach(_lib ${_ojay_runtimes})
  get_filename_component(_name "${_lib}" NAME_WE)
  string(REGEX REPLACE "^libojayrt_" "" _name "${_name}")
  if(NOT TARGET ojay::rt_${_name})
    add_library(ojay::rt_${_name} STATIC IMPORTED GLOBAL)
    set_target_properties(ojay::rt_${_name} PROPERTIES IMPORTED_LOCATION "${_lib}")
    if(_name MATCHES "_hosted$")
      set_target_properties(ojay::rt_${_name} PROPERTIES INTERFACE_LINK_LIBRARIES m)
    endif()
  endif()
endforeach()

# The files a Jai source #loads, recursively (relative to the file that loads them).
function(_ojay_jai_loads source out)
  set(result "")
  set(queue "${source}")
  while(queue)
    list(POP_FRONT queue f)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${f}")
    get_filename_component(dir "${f}" DIRECTORY)
    file(STRINGS "${f}" lines REGEX "#load[ \t]+\"[^\"]+\"")
    foreach(line IN LISTS lines)
      if(line MATCHES "^[ \t]*//")
        continue()
      endif()
      string(REGEX REPLACE ".*#load[ \t]+\"([^\"]+)\".*" "\\1" name "${line}")
      get_filename_component(path "${name}" ABSOLUTE BASE_DIR "${dir}")
      if(EXISTS "${path}" AND NOT path IN_LIST result)
        list(APPEND result "${path}")
        list(APPEND queue "${path}")
      endif()
    endforeach()
  endwhile()
  set(${out} "${result}" PARENT_SCOPE)
endfunction()

function(ojay_target_jai target source)
  cmake_parse_arguments(J "" "ARCH;OS;COMPILER" "OPTIONS" ${ARGN})
  if(NOT J_ARCH)
    set(J_ARCH arm32)
  endif()
  if(NOT J_OS)
    if(OJAY_DEFAULT_OS AND J_ARCH STREQUAL "arm32")
      set(J_OS ${OJAY_DEFAULT_OS})
    else()
      set(J_OS none)
    endif()
  endif()
  if(NOT J_COMPILER)
    string(TOUPPER "${J_ARCH}" _ARCH)
    set(J_COMPILER "${OJAY_${_ARCH}}")
    if(NOT J_COMPILER)
      message(FATAL_ERROR "ojay_target_jai: no ojay-${J_ARCH} in ${OJAY_PREFIX}/bin")
    endif()
  endif()
  if(NOT DEFINED J_OPTIONS)
    set(J_OPTIONS ${OJAY_OPTIONS})
  endif()
  set(os_flags "")
  if(NOT J_OS STREQUAL "none")
    set(os_flags --os ${J_OS})
  endif()
  get_filename_component(src "${source}" ABSOLUTE)
  get_filename_component(name "${src}" NAME_WE)
  _ojay_jai_loads("${src}" loads)
  set(obj "${CMAKE_CURRENT_BINARY_DIR}/ojay/${target}/${name}.o")
  add_custom_command(
    OUTPUT "${obj}"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/ojay/${target}"
    COMMAND "${J_COMPILER}" ${J_OPTIONS} ${os_flags} "${src}" -o "${obj}"
    DEPENDS "${src}" ${loads} "${J_COMPILER}"
    COMMENT "ojay: ${name}.jai (ojay-${J_ARCH} ${os_flags})"
    VERBATIM)
  set_source_files_properties("${obj}" PROPERTIES EXTERNAL_OBJECT TRUE GENERATED TRUE)
  target_sources(${target} PRIVATE "${obj}")
endfunction()
