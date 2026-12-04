// OpenGL ES 3.2 bindings and dynamic procedure loader for Linux (x86-64 and AArch64).
//
// All GLES3 entry points live in `gles3: GLES3_Procedures` (exported via
// `using gles3;`) and are loaded after a context is current:
//
//   gles3_load(eglGetProcAddress);
//   // or: gles3_load(SDL_GL_GetProcAddress);
//   // or: gles3_load_from_library();

#assert OS == .LINUX && (CPU == .X64 || CPU == .ARM64), "the GLES3 module is for Linux on x86-64 and AArch64";

#load "bindings.jai";

#scope_file
#import "Basic";
DL :: #import "Dynamic_Library";
#scope_export

GLES3_Void_Proc :: #type () #c_call;
GLES3_Get_Proc_Address :: #type (name: *u8) -> *void #c_call;
GLES3_Get_Proc_Address_Fn :: #type (name: *u8) -> GLES3_Void_Proc #c_call;

gles3_load :: (procs: *GLES3_Procedures, get_proc: GLES3_Get_Proc_Address) -> s64 {
    info := type_info(GLES3_Procedures);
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

gles3_load :: (procs: *GLES3_Procedures, get_proc: GLES3_Get_Proc_Address_Fn) -> s64 {
    return gles3_load(procs, cast(GLES3_Get_Proc_Address) get_proc);
}

gles3_load :: (get_proc: GLES3_Get_Proc_Address) -> s64 {
    return gles3_load(*gles3, get_proc);
}

gles3_load :: (get_proc: GLES3_Get_Proc_Address_Fn) -> s64 {
    return gles3_load(*gles3, cast(GLES3_Get_Proc_Address) get_proc);
}

gles3_load_from_library :: (procs: *GLES3_Procedures = *gles3) -> s64, bool {
    lib, ok := DL.try_open_library(.["libGLESv2.so.2", "libGLESv2.so"]);
    if !ok  return 0, false;
    info := type_info(GLES3_Procedures);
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
