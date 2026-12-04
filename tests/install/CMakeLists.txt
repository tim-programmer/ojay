# A C program with Jai code, built against an installed ojay through
# find_package(ojay) (tests/run_tests.py installs ojay into a temporary prefix,
# builds this with -DCMAKE_PREFIX_PATH=<prefix>, runs it and compares its
# output with expected.out).
cmake_minimum_required(VERSION 3.20)
project(ojay_install_test C)

find_package(ojay 0.1 REQUIRED)

add_executable(install_test main.c)
ojay_target_jai(install_test greet.jai ARCH x86_64)
target_link_libraries(install_test PRIVATE ojay::rt_x86_64_hosted)

# What the package provides besides.
foreach(f "${OJAY_LIB}/boards/mcxn947-flash.ld" "${OJAY_LIB}/rtos/ojay_rtos.h"
          "${OJAY_LIB}/rtos/zephyr/zephyr/module.yml" "${OJAY_TOOLS}/run_mcxn947.py" "${OJAY_TOOLS}/mcxn947.cfg"
          "${OJAY_TOOLS}/c2jai.py" "${OJAY_TOOLS}/gen_modules.py"
          "${OJAY_MODULES}/Dynamic_Library.jai" "${OJAY_MODULES}/SDL3/module.jai"
          "${OJAY_MODULES}/GL/module.jai" "${OJAY_MODULES}/Vulkan/module.jai"
          "${OJAY_PREFIX}/share/doc/ojay/README.md" "${OJAY_PREFIX}/share/doc/ojay/docs/building.md")
  if(NOT EXISTS "${f}")
    message(FATAL_ERROR "missing from the install: ${f}")
  endif()
endforeach()
if(NOT OJAY_ARM32 OR NOT OJAY_RISCV OR NOT TARGET ojay::rt_arm32_freertos)
  message(FATAL_ERROR "the install lacks a compiler or runtime")
endif()
message(STATUS "ojay ${OJAY_VERSION} at ${OJAY_PREFIX}")
