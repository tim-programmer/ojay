// EGL 1.5 bindings for Linux (x86-64 and AArch64): context & surface creation
// for OpenGL and OpenGL ES (Wayland, X11, GBM/DRM, and headless surfaceless).
//
// Linking: `ld.lld` honors `.deplibs` (`libEGL`); with GNU ld, pass `-lEGL`.

#assert OS == .LINUX && (CPU == .X64 || CPU == .ARM64), "the EGL module is for Linux on x86-64 and AArch64";

#load "bindings.jai";

// Common EGL platform extension constants (EGL_KHR_platform_* / EGL_MESA_platform_surfaceless).
EGL_PLATFORM_WAYLAND_KHR      :: 0x31D8;
EGL_PLATFORM_X11_KHR          :: 0x31D5;
EGL_PLATFORM_GBM_KHR          :: 0x31D7;
EGL_PLATFORM_SURFACELESS_MESA :: 0x31DD;
EGL_PLATFORM_DEVICE_EXT       :: 0x313F;
