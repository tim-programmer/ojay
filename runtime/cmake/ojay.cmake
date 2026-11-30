# CMake support for building Jai code with ojay into C projects
# (lib/ojay/cmake/ojay.cmake in an ojay build or install):
#
#   include(<ojay>/lib/ojay/cmake/ojay.cmake)
#   ojay_target_jai(<target> <file.jai> [OS none|freertos|zephyr] [COMPILER <ojay-*>]
#                   [OPTIONS <ojay options>...])
#
# compiles <file.jai> (and whatever it #loads, which are dependencies too) with
# ojay-arm32 into one object file and adds that to <target>'s sources. The
# program's #program_export procedures are then C functions of the target,
# and its #foreign procedures resolve against what the target links. OS is
# the --os the code is compiled for (default: OJAY_DEFAULT_OS, which the
# Zephyr module sets to zephyr, else none). OPTIONS default to OJAY_OPTIONS
# (-O2).
#
# Also sets OJAY_PREFIX, OJAY_LIB (the runtime libraries, board linker scripts
# and RTOS glue) and OJAY_ARM32.

get_filename_component(OJAY_PREFIX "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
set(OJAY_LIB "${OJAY_PREFIX}/lib/ojay")
find_program(OJAY_ARM32 ojay-arm32 HINTS "${OJAY_PREFIX}/bin" NO_DEFAULT_PATH)
if(NOT OJAY_ARM32)
  message(FATAL_ERROR "ojay: no ojay-arm32 in ${OJAY_PREFIX}/bin")
endif()
set(OJAY_OPTIONS "-O2" CACHE STRING "ojay compiler options for ojay_target_jai")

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
  cmake_parse_arguments(J "" "OS;COMPILER" "OPTIONS" ${ARGN})
  if(NOT J_OS)
    if(OJAY_DEFAULT_OS)
      set(J_OS ${OJAY_DEFAULT_OS})
    else()
      set(J_OS none)
    endif()
  endif()
  if(NOT J_COMPILER)
    set(J_COMPILER "${OJAY_ARM32}")
  endif()
  if(NOT DEFINED J_OPTIONS)
    set(J_OPTIONS ${OJAY_OPTIONS})
  endif()
  get_filename_component(src "${source}" ABSOLUTE)
  get_filename_component(name "${src}" NAME_WE)
  _ojay_jai_loads("${src}" loads)
  set(obj "${CMAKE_CURRENT_BINARY_DIR}/ojay/${target}/${name}.o")
  add_custom_command(
    OUTPUT "${obj}"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/ojay/${target}"
    COMMAND "${J_COMPILER}" ${J_OPTIONS} --os ${J_OS} "${src}" -o "${obj}"
    DEPENDS "${src}" ${loads} "${J_COMPILER}"
    COMMENT "ojay: ${name}.jai (--os ${J_OS})"
    VERBATIM)
  set_source_files_properties("${obj}" PROPERTIES EXTERNAL_OBJECT TRUE GENERATED TRUE)
  target_sources(${target} PRIVATE "${obj}")
endfunction()
