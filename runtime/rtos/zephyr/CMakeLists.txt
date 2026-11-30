# The ojay Zephyr module (lib/ojay/rtos/zephyr in an ojay build or install):
# add it with EXTRA_ZEPHYR_MODULES and set CONFIG_OJAY=y. The application then
# compiles its Jai code with ojay_target_jai(app <file.jai>) (cmake/ojay.cmake).
if(CONFIG_OJAY)
  include(${CMAKE_CURRENT_LIST_DIR}/../../cmake/ojay.cmake)
  zephyr_library_named(ojay_glue)
  zephyr_library_sources(ojay_zephyr.c)
  # The runtime after the application's objects (it needs the glue above,
  # Zephyr's libraries and the C library, which the link brings in later).
  zephyr_link_libraries(${OJAY_LIB}/libojayrt_arm32_zephyr.a)
  # Zephyr's linker script puts the thread-local storage template (which the
  # Jai context needs) in a segment that GNU ld reports as RWX; any Zephyr
  # application with CONFIG_THREAD_LOCAL_STORAGE gets the warning.
  zephyr_ld_options(-Wl,--no-warn-rwx-segments)
  set(OJAY_DEFAULT_OS zephyr CACHE INTERNAL "")
endif()
