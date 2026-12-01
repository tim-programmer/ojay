# find_package(ojay): the ojay compilers, runtime libraries and CMake helper of
# this build or install (lib/cmake/ojay/ in it). Provides ojay_target_jai(),
# the imported runtime libraries ojay::rt_<name> and the OJAY_* variables:
# see lib/ojay/cmake/ojay.cmake.
include("${CMAKE_CURRENT_LIST_DIR}/../../ojay/cmake/ojay.cmake")
set(ojay_FOUND TRUE)
