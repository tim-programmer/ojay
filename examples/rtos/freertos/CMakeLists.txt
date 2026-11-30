# FreeRTOS + Jai on the FRDM-MCXN947: a C application (FreeRTOS, startup
# code, a C task) with Jai code (../app.jai) compiled by ojay-arm32
# --os freertos.
#
#   cmake -S examples/rtos/freertos -B build-freertos -G Ninja   # -DOJAY=<ojay build or install prefix>
#   ninja -C build-freertos                # -> freertos_app.elf
#   ninja -C build-freertos run            # program it, run it, show the console (tools/run_mcxn947.py)
#   ninja -C build-freertos flash          # program it and reset the board (console on the VCOM)
#
# The FreeRTOS kernel is fetched (FREERTOS_KERNEL_TAG), or taken from a
# checkout: -DFREERTOS_KERNEL_PATH=<FreeRTOS-Kernel>.
#
# What the ojay part takes (and what any C project needs for Jai under FreeRTOS):
#   * ojay.cmake's ojay_target_jai(), which compiles the Jai code into an object
#     of the executable;
#   * lib/ojay/rtos/freertos: ojay_freertos.h, included at the end of
#     FreeRTOSConfig.h, and ojay_freertos.c, compiled with the application;
#   * libojayrt_arm32_freertos.a, the runtime, linked after the objects.
cmake_minimum_required(VERSION 3.20)
if(NOT CMAKE_TOOLCHAIN_FILE)
  set(CMAKE_TOOLCHAIN_FILE "${CMAKE_CURRENT_SOURCE_DIR}/arm-none-eabi.cmake")
endif()
project(ojay_freertos_example C ASM)

get_filename_component(_ojay_root "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
set(OJAY "${_ojay_root}/build" CACHE PATH "ojay build directory or install prefix")
include("${OJAY}/lib/ojay/cmake/ojay.cmake")

# ---------------------------------------------------------------- FreeRTOS

set(FREERTOS_KERNEL_TAG "V11.3.3" CACHE STRING "the FreeRTOS-Kernel release to fetch")
set(FREERTOS_KERNEL_PATH "" CACHE PATH "a FreeRTOS-Kernel checkout to use instead of fetching one")

# FreeRTOS's own CMake integration: its config (FreeRTOSConfig.h, which
# includes ojay_freertos.h), port and heap.
add_library(freertos_config INTERFACE)
target_include_directories(freertos_config SYSTEM INTERFACE
  "${CMAKE_CURRENT_SOURCE_DIR}" "${OJAY_LIB}/rtos/freertos")
set(FREERTOS_PORT GCC_ARM_CM33_NTZ_NONSECURE CACHE STRING "")
set(FREERTOS_HEAP 4 CACHE STRING "")

include(FetchContent)
if(FREERTOS_KERNEL_PATH)
  set(FETCHCONTENT_SOURCE_DIR_FREERTOS_KERNEL "${FREERTOS_KERNEL_PATH}")
endif()
FetchContent_Declare(freertos_kernel
  GIT_REPOSITORY https://github.com/FreeRTOS/FreeRTOS-Kernel.git
  GIT_TAG ${FREERTOS_KERNEL_TAG}
  GIT_SHALLOW TRUE)
FetchContent_MakeAvailable(freertos_kernel)

# ---------------------------------------------------------------- the application

add_executable(app startup.c main.c "${OJAY_LIB}/rtos/freertos/ojay_freertos.c")
set_target_properties(app PROPERTIES OUTPUT_NAME freertos_app SUFFIX .elf)
target_compile_options(app PRIVATE -Wall -Wextra)
target_link_libraries(app PRIVATE freertos_kernel freertos_config)

ojay_target_jai(app ../app.jai OS freertos)

target_link_options(app PRIVATE
  -T "${CMAKE_CURRENT_SOURCE_DIR}/mcxn947-freertos.ld" "-L${OJAY_LIB}/boards"
  "-Wl,-Map=${CMAKE_CURRENT_BINARY_DIR}/freertos_app.map")
target_link_libraries(app PRIVATE "${OJAY_LIB}/libojayrt_arm32_freertos.a" m)
set_property(TARGET app APPEND PROPERTY LINK_DEPENDS
  "${CMAKE_CURRENT_SOURCE_DIR}/mcxn947-freertos.ld" "${OJAY_LIB}/libojayrt_arm32_freertos.a")

# ---------------------------------------------------------------- running it

find_package(Python3 COMPONENTS Interpreter)
set(_runner "${_ojay_root}/tools/run_mcxn947.py")
if(Python3_Interpreter_FOUND AND EXISTS "${_runner}")
  # --uart: the program's console is the UART (FreeRTOS takes no semihosting);
  # the runner reads its exit status from the core once it has stopped.
  add_custom_target(run
    COMMAND "${Python3_EXECUTABLE}" "${_runner}" --flash --uart "$<TARGET_FILE:app>"
    DEPENDS app USES_TERMINAL VERBATIM)
  add_custom_target(flash
    COMMAND "${Python3_EXECUTABLE}" "${_runner}" --program-only "$<TARGET_FILE:app>"
    DEPENDS app USES_TERMINAL VERBATIM)
endif()
