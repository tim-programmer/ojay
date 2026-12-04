// X11 (Xlib, Xutil, keysyms) bindings for Linux (x86-64 and AArch64).
//
// Linking: `ld.lld` honors `.deplibs` (`libX11`); with GNU ld, pass `-lX11`.

#assert OS == .LINUX && (CPU == .X64 || CPU == .ARM64), "the X11 module is for Linux on x86-64 and AArch64";

#load "bindings.jai";

// Standard Xlib macro equivalents (forwarded to Xlib's exported functions).
DefaultScreen     :: inline (dpy: *Display) -> s32 { return XDefaultScreen(dpy); }
DefaultRootWindow :: inline (dpy: *Display) -> Window { return XDefaultRootWindow(dpy); }
RootWindow        :: inline (dpy: *Display, scr: s32) -> Window { return XRootWindow(dpy, scr); }
BlackPixel        :: inline (dpy: *Display, scr: s32) -> u64 { return XBlackPixel(dpy, scr); }
WhitePixel        :: inline (dpy: *Display, scr: s32) -> u64 { return XWhitePixel(dpy, scr); }
DefaultVisual     :: inline (dpy: *Display, scr: s32) -> *Visual { return XDefaultVisual(dpy, scr); }
DefaultDepth      :: inline (dpy: *Display, scr: s32) -> s32 { return XDefaultDepth(dpy, scr); }
DefaultColormap   :: inline (dpy: *Display, scr: s32) -> Colormap { return XDefaultColormap(dpy, scr); }
DefaultGC         :: inline (dpy: *Display, scr: s32) -> GC { return XDefaultGC(dpy, scr); }
