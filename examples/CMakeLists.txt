# Builds the ojay examples. The ojay compilers only produce object files, so
# each example is compiled with the right ojay-<arch> and then linked with
# that platform's normal linker against the ojay runtime library:
#
#   cmake -S examples -B examples/build -G Ninja    # -DOJAY=<build or install prefix>
#   ninja -C examples/build                         # every example for every board it supports
#   ninja -C examples/build timer_irq-mcxn947       # one example, one board
#   ninja -C examples/build run-timer_irq-mcxn947   # build it and run it on the attached board
#
# Each example is built for the boards it lists in ojay_example() below:
#
#   linux     x86-64 Linux:  <name>              run-<name>-linux
#   mcxn947   FRDM-MCXN947:  <name>-mcxn947.elf  run-<name>-mcxn947   (tools/run_mcxn947.py)
#                                                flash-<name>-mcxn947 (program it, then reset:
#                                                    it runs without a debugger, console on the VCOM)
#   esp32c6   ESP32-C6:      <name>-esp32c6.elf  run-<name>-esp32c6   (tools/run_esp32c6.py: into SRAM)
#                                                flash-<name>-esp32c6 (as the application for the
#                                                    ESP-IDF bootloader, esptool write-flash 0x10000)
#
# The RTOS examples (rtos/: FreeRTOS and Zephyr applications with Jai code)
# are CMake projects of their own, built here as external projects:
#
#   rtos_freertos-mcxn947   rtos/freertos/freertos_app.elf   run-/flash-rtos_freertos-mcxn947
#   rtos_zephyr-mcxn947     rtos/zephyr/zephyr/zephyr.elf    run-/flash-rtos_zephyr-mcxn947
#
# (run- programs the image and shows its console: tools/run_mcxn947.py --flash
# --uart.) FREERTOS_KERNEL_PATH gives a FreeRTOS-Kernel checkout (else it is
# fetched); ZEPHYR_BASE a Zephyr tree (default: $ZEPHYR_BASE, else
# ~/zephyrproject/zephyr), ZEPHYR_PYTHON the Python with Zephyr's packages
# (default: the workspace's .venv). Without the Zephyr SDK (ZEPHYR_SDK_INSTALL_DIR)
# Zephyr builds with arm-none-eabi-gcc.
#
# A board whose toolchain isn't found is skipped (with a message).
# OJAY_MCXN947_IMAGE=ram links the MCX N947 images into SRAM (mcxn947-ram.ld)
# instead of flash; the run targets then load them without touching flash.

cmake_minimum_required(VERSION 3.20)
project(ojay_examples NONE)

get_filename_component(_ojay_root "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)
set(OJAY "${_ojay_root}/build" CACHE PATH "ojay build directory or install prefix (bin/ojay-*, lib/ojay)")
set(OJAY_OPT "-O2" CACHE STRING "ojay optimization option")
set(OJAY_MCXN947_IMAGE "flash" CACHE STRING "MCX N947 images: flash (mcxn947-flash.ld) or ram (mcxn947-ram.ld)")
set_property(CACHE OJAY_MCXN947_IMAGE PROPERTY STRINGS flash ram)

set(OJAY_LIB "${OJAY}/lib/ojay")
set(OJAY_TOOLS "${OJAY}/share/ojay/tools")   # (the board runners)
find_package(Python3 COMPONENTS Interpreter)

# ---------------------------------------------------------------- toolchains

set(_boards "")

find_program(OJAY_X86_64 ojay-x86_64 HINTS "${OJAY}/bin" NO_DEFAULT_PATH)
find_program(HOST_CC NAMES cc gcc clang)
if(OJAY_X86_64 AND HOST_CC)
  list(APPEND _boards linux)
endif()

find_program(OJAY_ARM32 ojay-arm32 HINTS "${OJAY}/bin" NO_DEFAULT_PATH)
find_program(ARM_CC arm-none-eabi-gcc)
if(OJAY_ARM32 AND ARM_CC)
  list(APPEND _boards mcxn947)
endif()

# riscv32-esp-elf-gcc: on PATH, or the newest one ESP-IDF installed.
file(GLOB _esp_gccs "$ENV{HOME}/.espressif/tools/riscv32-esp-elf/*/riscv32-esp-elf/bin")
list(SORT _esp_gccs COMPARE NATURAL ORDER DESCENDING)
find_program(OJAY_RISCV ojay-riscv HINTS "${OJAY}/bin" NO_DEFAULT_PATH)
find_program(RISCV_CC riscv32-esp-elf-gcc HINTS ${_esp_gccs})
find_program(ESPTOOL NAMES esptool esptool.py)
if(OJAY_RISCV AND RISCV_CC)
  list(APPEND _boards esp32c6)
endif()

foreach(b linux mcxn947 esp32c6)
  if(NOT b IN_LIST _boards)
    message(STATUS "ojay examples: no compiler or linker for ${b}; its examples are skipped")
  endif()
endforeach()
if(NOT EXISTS "${OJAY_LIB}")
  message(FATAL_ERROR "no ojay runtime at ${OJAY_LIB}: build ojay first, or set -DOJAY=<prefix>")
endif()

set(_libc_group -Wl,--start-group -lm -lc_nano -lgcc -Wl,--end-group)

set(_link_mcxn947
  ${ARM_CC} -mcpu=cortex-m33 -mthumb -mfloat-abi=hard -mfpu=fpv5-sp-d16
  -nostdlib -nostartfiles -Wl,--gc-sections -Wl,--no-warn-rwx-segments -Wl,--no-warn-execstack
  -L${OJAY_LIB}/boards -T mcxn947-${OJAY_MCXN947_IMAGE}.ld)
set(_libs_mcxn947 ${OJAY_LIB}/libojayrt_arm32_baremetal.a ${_libc_group})

set(_link_esp32c6
  ${RISCV_CC} -march=rv32imac_zicsr_zifencei -mabi=ilp32
  -nostdlib -nostartfiles -Wl,--gc-sections -L${OJAY_LIB}/boards)
set(_libs_esp32c6 ${OJAY_LIB}/libojayrt_riscv32_esp32c6.a ${_libc_group})

# ---------------------------------------------------------------- helpers

# The files a Jai source #loads (recursively, relative to the file), so that
# editing a shared file rebuilds what loads it. Re-scanned when a source changes.
function(_ojay_loads source out)
  set(result "")
  set(queue "${source}")
  while(queue)
    list(POP_FRONT queue f)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${f}")
    get_filename_component(dir "${f}" DIRECTORY)
    file(STRINGS "${f}" lines REGEX "#load[ \t]+\"[^\"]+\"")   # (also `#if X  #load "x.jai";`)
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

# Compiles <name>.jai with one ojay compiler: <name>.<suffix>.o
function(_ojay_compile name source compiler suffix out)
  _ojay_loads("${source}" loads)
  set(obj "${CMAKE_CURRENT_BINARY_DIR}/${name}.${suffix}.o")
  add_custom_command(
    OUTPUT "${obj}"
    COMMAND "${compiler}" ${OJAY_OPT} "${source}" -o "${obj}"
    DEPENDS "${source}" ${loads} "${compiler}"
    COMMENT "ojay: ${name}.jai -> ${name}.${suffix}.o"
    VERBATIM)
  set(${out} "${obj}" PARENT_SCOPE)
endfunction()

# ojay_example(<name> [SOURCE file.jai] BOARDS linux|mcxn947|esp32c6... [LINUX_LIBS ...])
function(ojay_example name)
  cmake_parse_arguments(EX "" "SOURCE" "BOARDS;LINUX_LIBS" ${ARGN})
  if(NOT EX_SOURCE)
    set(EX_SOURCE "${name}.jai")
  endif()
  get_filename_component(source "${EX_SOURCE}" ABSOLUTE)

  if("linux" IN_LIST EX_BOARDS AND "linux" IN_LIST _boards)
    _ojay_compile(${name} "${source}" "${OJAY_X86_64}" x86_64 obj)
    set(exe "${CMAKE_CURRENT_BINARY_DIR}/${name}")
    add_custom_command(
      OUTPUT "${exe}"
      COMMAND "${HOST_CC}" "${obj}" ${OJAY_LIB}/libojayrt_x86_64_hosted.a ${EX_LINUX_LIBS} -lm -o "${exe}"
      DEPENDS "${obj}" ${OJAY_LIB}/libojayrt_x86_64_hosted.a
      COMMENT "link: ${name}"
      VERBATIM)
    add_custom_target(${name}-linux ALL DEPENDS "${exe}")
    add_custom_target(run-${name}-linux COMMAND "${exe}" DEPENDS "${exe}" USES_TERMINAL VERBATIM)
  endif()

  if("mcxn947" IN_LIST EX_BOARDS AND "mcxn947" IN_LIST _boards)
    _ojay_compile(${name} "${source}" "${OJAY_ARM32}" arm32 obj)
    set(elf "${CMAKE_CURRENT_BINARY_DIR}/${name}-mcxn947.elf")
    add_custom_command(
      OUTPUT "${elf}"
      COMMAND ${_link_mcxn947} "${obj}" ${_libs_mcxn947} -o "${elf}"
      DEPENDS "${obj}" ${OJAY_LIB}/libojayrt_arm32_baremetal.a
              ${OJAY_LIB}/boards/mcxn947-${OJAY_MCXN947_IMAGE}.ld
      COMMENT "link: ${name}-mcxn947.elf (${OJAY_MCXN947_IMAGE})"
      VERBATIM)
    add_custom_target(${name}-mcxn947 ALL DEPENDS "${elf}")
    if(Python3_Interpreter_FOUND)
      set(run "${Python3_EXECUTABLE}" "${OJAY_TOOLS}/run_mcxn947.py")
      if(OJAY_MCXN947_IMAGE STREQUAL "flash")
        add_custom_target(run-${name}-mcxn947 COMMAND ${run} --flash "${elf}"
                          DEPENDS "${elf}" USES_TERMINAL VERBATIM)
        add_custom_target(flash-${name}-mcxn947 COMMAND ${run} --program-only "${elf}"
                          DEPENDS "${elf}" USES_TERMINAL VERBATIM)
      else()
        add_custom_target(run-${name}-mcxn947 COMMAND ${run} "${elf}"
                          DEPENDS "${elf}" USES_TERMINAL VERBATIM)
      endif()
    endif()
  endif()

  if("esp32c6" IN_LIST EX_BOARDS AND "esp32c6" IN_LIST _boards)
    _ojay_compile(${name} "${source}" "${OJAY_RISCV}" riscv obj)
    set(elf "${CMAKE_CURRENT_BINARY_DIR}/${name}-esp32c6.elf")
    add_custom_command(
      OUTPUT "${elf}"
      COMMAND ${_link_esp32c6} -T esp32c6.ld "${obj}" ${_libs_esp32c6} -o "${elf}"
      DEPENDS "${obj}" ${OJAY_LIB}/libojayrt_riscv32_esp32c6.a ${OJAY_LIB}/boards/esp32c6.ld
      COMMENT "link: ${name}-esp32c6.elf"
      VERBATIM)
    add_custom_target(${name}-esp32c6 ALL DEPENDS "${elf}")
    if(Python3_Interpreter_FOUND)
      add_custom_target(run-${name}-esp32c6
                        COMMAND "${Python3_EXECUTABLE}" "${OJAY_TOOLS}/run_esp32c6.py" "${elf}"
                        DEPENDS "${elf}" USES_TERMINAL VERBATIM)
    endif()
    if(ESPTOOL)
      # The same program linked to boot from flash through the ESP-IDF bootloader.
      set(app "${CMAKE_CURRENT_BINARY_DIR}/${name}-esp32c6-app.elf")
      set(bin "${CMAKE_CURRENT_BINARY_DIR}/${name}-esp32c6-app.bin")
      add_custom_command(
        OUTPUT "${bin}"
        COMMAND ${_link_esp32c6} -T esp32c6-app.ld "${obj}" ${_libs_esp32c6} -o "${app}"
        COMMAND "${ESPTOOL}" --chip esp32c6 elf2image --output "${bin}" "${app}"
        DEPENDS "${obj}" ${OJAY_LIB}/libojayrt_riscv32_esp32c6.a ${OJAY_LIB}/boards/esp32c6-app.ld
        BYPRODUCTS "${app}"
        COMMENT "link: ${name}-esp32c6-app.bin"
        VERBATIM)
      add_custom_target(${name}-esp32c6-app DEPENDS "${bin}")
      add_custom_target(flash-${name}-esp32c6
                        COMMAND "${ESPTOOL}" --chip esp32c6 write-flash 0x10000 "${bin}"
                        DEPENDS "${bin}" USES_TERMINAL VERBATIM)
    endif()
  endif()
endfunction()

# ---------------------------------------------------------------- the examples

ojay_example(hello       BOARDS linux mcxn947 esp32c6)  # a tour of the language
ojay_example(blink       BOARDS mcxn947)                # registers by hand, polling SysTick
ojay_example(timer_irq   BOARDS mcxn947)                # a Jai interrupt handler (RAM vector table)
ojay_example(breathe     BOARDS mcxn947)                # #run-computed tables, PWM from an interrupt
ojay_example(rgb_threads BOARDS mcxn947)                # threads, time slicing, mutex, semaphore
ojay_example(chip_info   BOARDS linux mcxn947 esp32c6)  # #run tables, #run,host, chip registers, #asm
ojay_example(monitor     BOARDS linux mcxn947 esp32c6)  # an interactive console: peek, poke, LEDs

# Linux desktop graphics / font examples (optional: skipped when system dev libs are missing)
if("linux" IN_LIST _boards)
  find_package(PkgConfig QUIET)
  if(PkgConfig_FOUND)
    pkg_check_modules(SDL3 QUIET sdl3)
    pkg_check_modules(VULKAN QUIET vulkan)
    pkg_check_modules(FREETYPE QUIET freetype2)
  endif()
  if(SDL3_FOUND)
    ojay_example(sdl3_2d BOARDS linux LINUX_LIBS ${SDL3_LDFLAGS})
    ojay_example(sdl3_gl BOARDS linux LINUX_LIBS ${SDL3_LDFLAGS})
    if(VULKAN_FOUND)
      ojay_example(sdl3_vulkan BOARDS linux LINUX_LIBS ${SDL3_LDFLAGS})
    else()
      message(STATUS "ojay examples: no vulkan (pkg-config); sdl3_vulkan is skipped")
    endif()
  else()
    message(STATUS "ojay examples: no sdl3 (pkg-config); sdl3_2d, sdl3_gl, sdl3_vulkan are skipped")
  endif()
  if(FREETYPE_FOUND)
    ojay_example(freetype_ascii BOARDS linux LINUX_LIBS ${FREETYPE_LDFLAGS})
  else()
    message(STATUS "ojay examples: no freetype2 (pkg-config); freetype_ascii is skipped")
  endif()
endif()

# ---------------------------------------------------------------- the RTOS examples

include(ExternalProject)
set(FREERTOS_KERNEL_PATH "" CACHE PATH "a FreeRTOS-Kernel checkout for rtos/freertos (default: fetch it)")
set(_zephyr_default "$ENV{ZEPHYR_BASE}")
if(NOT _zephyr_default AND EXISTS "$ENV{HOME}/zephyrproject/zephyr/VERSION")
  set(_zephyr_default "$ENV{HOME}/zephyrproject/zephyr")
endif()
set(ZEPHYR_BASE "${_zephyr_default}" CACHE PATH "a Zephyr tree for rtos/zephyr (empty: skip it)")
set(_python_default "")
if(ZEPHYR_BASE AND EXISTS "${ZEPHYR_BASE}/../.venv/bin/python")
  get_filename_component(_python_default "${ZEPHYR_BASE}/../.venv/bin/python" ABSOLUTE)
endif()
set(ZEPHYR_PYTHON "${_python_default}" CACHE FILEPATH "the Python with Zephyr's packages (empty: Zephyr's choice)")

# Adds run- and flash- targets for an external project's image.
function(_ojay_rtos_targets name elf)
  if(Python3_Interpreter_FOUND)
    set(run "${Python3_EXECUTABLE}" "${OJAY_TOOLS}/run_mcxn947.py")
    add_custom_target(run-${name} COMMAND ${run} --flash --uart "${elf}" DEPENDS ${name} USES_TERMINAL VERBATIM)
    add_custom_target(flash-${name} COMMAND ${run} --program-only "${elf}" DEPENDS ${name} USES_TERMINAL VERBATIM)
  endif()
endfunction()

if("mcxn947" IN_LIST _boards)
  set(_args "-DOJAY=${OJAY}")
  if(FREERTOS_KERNEL_PATH)
    list(APPEND _args "-DFREERTOS_KERNEL_PATH=${FREERTOS_KERNEL_PATH}")
  endif()
  ExternalProject_Add(rtos_freertos-mcxn947
    SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/rtos/freertos"
    BINARY_DIR "${CMAKE_CURRENT_BINARY_DIR}/rtos/freertos"
    CMAKE_ARGS ${_args}
    INSTALL_COMMAND ""
    BUILD_ALWAYS TRUE
    USES_TERMINAL_BUILD TRUE)
  _ojay_rtos_targets(rtos_freertos-mcxn947 "${CMAKE_CURRENT_BINARY_DIR}/rtos/freertos/freertos_app.elf")

  if(ZEPHYR_BASE)
    set(_env "ZEPHYR_BASE=${ZEPHYR_BASE}")
    set(_args "-DOJAY=${OJAY}" "-DBOARD=frdm_mcxn947/mcxn947/cpu0")
    if(ZEPHYR_PYTHON)
      list(APPEND _args "-DWEST_PYTHON=${ZEPHYR_PYTHON}")
    endif()
    if(NOT DEFINED ENV{ZEPHYR_TOOLCHAIN_VARIANT} AND NOT DEFINED ENV{ZEPHYR_SDK_INSTALL_DIR})
      string(REGEX REPLACE "gcc$" "" _prefix "${ARM_CC}")
      list(APPEND _args "-DZEPHYR_TOOLCHAIN_VARIANT=cross-compile" "-DCROSS_COMPILE=${_prefix}")
    endif()
    ExternalProject_Add(rtos_zephyr-mcxn947
      SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/rtos/zephyr"
      BINARY_DIR "${CMAKE_CURRENT_BINARY_DIR}/rtos/zephyr"
      CMAKE_COMMAND ${CMAKE_COMMAND} -E env ${_env} ${CMAKE_COMMAND}
      CMAKE_ARGS ${_args}
      INSTALL_COMMAND ""
      BUILD_ALWAYS TRUE
      USES_TERMINAL_BUILD TRUE)
    _ojay_rtos_targets(rtos_zephyr-mcxn947 "${CMAKE_CURRENT_BINARY_DIR}/rtos/zephyr/zephyr/zephyr.elf")
  else()
    message(STATUS "ojay examples: no Zephyr (set ZEPHYR_BASE); rtos/zephyr is skipped")
  endif()
endif()
