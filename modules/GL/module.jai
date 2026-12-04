// OpenGL 4.6 Core Profile bindings and dynamic procedure loader for Linux
// (x86-64 and AArch64).
//
// All OpenGL entry points live in `gl: GL_Procedures` (exported via `using gl;`)
// and are loaded at runtime after a GL context is current:
//
//   #import "SDL3";
//   #import "GL";
//   ...
//   gl_load(SDL_GL_GetProcAddress);
//   glClearColor(0.1, 0.2, 0.3, 1.0);
//   glClear(GL_COLOR_BUFFER_BIT);
//
// Or from EGL / GLX:
//   gl_load(eglGetProcAddress);
//   gl_load_from_library();

#assert OS == .LINUX && (CPU == .X64 || CPU == .ARM64), "the GL module is for Linux on x86-64 and AArch64";

#load "bindings.jai";

#scope_file
#import "Basic";
DL :: #import "Dynamic_Library";
#scope_export

GL_Void_Proc :: #type () #c_call;
GL_Get_Proc_Address :: #type (name: *u8) -> *void #c_call;
GL_Get_Proc_Address_Fn :: #type (name: *u8) -> GL_Void_Proc #c_call;

// Populates every procedure pointer in `procs` via `get_proc`, returning how
// many entry points resolved to non-null pointers.
gl_load :: (procs: *GL_Procedures, get_proc: GL_Get_Proc_Address) -> s64 {
    info := type_info(GL_Procedures);
    base := cast(*u8) procs;
    buf: [256] u8 = ---;
    loaded: s64 = 0;
    for info.members {
        if it.type.type != .PROCEDURE  continue;
        if it.name.count >= buf.count  continue;
        memcpy(buf.data, it.name.data, it.name.count);
        buf[it.name.count] = 0;
        fn := get_proc(buf.data);
        slot := cast(**void) (base + it.offset_in_bytes);
        slot.* = fn;
        if fn  loaded += 1;
    }
    return loaded;
}

// Convenience overload for SDL3's SDL_GL_GetProcAddress and EGL's eglGetProcAddress,
// whose return type is a `#c_call` function pointer rather than `*void`.
gl_load :: (procs: *GL_Procedures, get_proc: GL_Get_Proc_Address_Fn) -> s64 {
    return gl_load(procs, cast(GL_Get_Proc_Address) get_proc);
}

// Loads into the module's default `gl` procedure table.
gl_load :: (get_proc: GL_Get_Proc_Address) -> s64 {
    return gl_load(*gl, get_proc);
}

gl_load :: (get_proc: GL_Get_Proc_Address_Fn) -> s64 {
    return gl_load(*gl, cast(GL_Get_Proc_Address) get_proc);
}

// Opens libGL dynamically and loads `procs` via glXGetProcAddressARB / dlsym.
gl_load_from_library :: (procs: *GL_Procedures = *gl) -> s64, bool {
    lib, ok := DL.try_open_library(.["libGL.so.1", "libGL.so", "libOpenGL.so.0"]);
    if !ok  return 0, false;
    get_proc := DL.get_proc(lib, "glXGetProcAddressARB", GL_Get_Proc_Address);
    if !get_proc  get_proc = DL.get_proc(lib, "glXGetProcAddress", GL_Get_Proc_Address);
    if get_proc {
        return gl_load(procs, get_proc), true;
    }
    // Fallback: direct dlsym on libGL.
    info := type_info(GL_Procedures);
    base := cast(*u8) procs;
    loaded: s64 = 0;
    for info.members {
        if it.type.type != .PROCEDURE  continue;
        fn := DL.get_symbol(lib, it.name);
        slot := cast(**void) (base + it.offset_in_bytes);
        slot.* = fn;
        if fn  loaded += 1;
    }
    return loaded, loaded > 0;
}
