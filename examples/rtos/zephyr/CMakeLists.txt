# Zephyr + Jai on the FRDM-MCXN947: a Zephyr application (src/main.c) with
# Jai code (../app.jai) compiled by ojay-arm32 --os zephyr, through the ojay
# Zephyr module.
#
#   west build -b frdm_mcxn947/mcxn947/cpu0 examples/rtos/zephyr -- -DOJAY=<ojay build or install prefix>
#   tools/run_mcxn947.py --flash --uart build/zephyr/zephyr.elf    # run it, show the console
#   west flash                                                     # (or with LinkServer)
#
# With the system's GNU Arm toolchain instead of the Zephyr SDK:
#   ZEPHYR_TOOLCHAIN_VARIANT=cross-compile CROSS_COMPILE=/usr/bin/arm-none-eabi- west build ...
#
# What the ojay part takes (and what any Zephyr application needs for Jai):
#   * the module, lib/ojay/rtos/zephyr, in EXTRA_ZEPHYR_MODULES, and
#     CONFIG_OJAY=y (prj.conf), which links the runtime and its glue and turns
#     on thread-local storage for the Jai context;
#   * ojay_target_jai(app <file.jai>), which compiles the Jai code into the app.
cmake_minimum_required(VERSION 3.20.0)

get_filename_component(_ojay_root "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
set(OJAY "${_ojay_root}/build" CACHE PATH "ojay build directory or install prefix")
list(APPEND EXTRA_ZEPHYR_MODULES "${OJAY}/lib/ojay/rtos/zephyr")

if(NOT BOARD)
  set(BOARD frdm_mcxn947/mcxn947/cpu0)
endif()
if("$ENV{ZEPHYR_TOOLCHAIN_VARIANT}" STREQUAL "cross-compile" OR ZEPHYR_TOOLCHAIN_VARIANT STREQUAL "cross-compile")
  list(APPEND EXTRA_CONF_FILE cross-compile.conf)
endif()

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(ojay_zephyr_example)

target_sources(app PRIVATE src/main.c)
ojay_target_jai(app ../app.jai)
