// Dynamic shared-library loading on Linux (x86-64 and AArch64), over POSIX
// dlopen / dlsym / dlclose / dlerror.
//
// Example:
//   lib, ok := try_open_library(.["libvulkan.so.1", "libvulkan.so"]);
//   if !ok { print("error: %\n", last_library_error()); return; }
//   defer close_library(lib);
//   sym := get_symbol(lib, "vkGetInstanceProcAddr");

#assert OS == .LINUX && (CPU == .X64 || CPU == .ARM64), "the Dynamic_Library module is for Linux on x86-64 and AArch64";

#scope_file
#import "Basic";
#import "POSIX";

// Copies `s` into `buf` with a trailing NUL when it fits, else allocates a C string
// (second return value is true when the caller must `free` the pointer).
temp_c_string :: (s: string, buf: *[512] u8) -> *u8, bool {
    if s.count < buf.count {
        if s.count > 0  memcpy(buf.data, s.data, s.count);
        buf.*[s.count] = 0;
        return buf.data, false;
    }
    return to_c_string(s), true;
}
#scope_export

Library_Handle :: #type,distinct *void;

// Opens a shared library by soname or path (empty string opens the main executable).
open_library :: (name: string, flags: s32 = RTLD_NOW | RTLD_LOCAL) -> Library_Handle, bool {
    if name.count == 0 {
        h := dlopen(null, flags);
        return cast(Library_Handle) h, h != null;
    }
    buf: [512] u8 = ---;
    c_str, owned := temp_c_string(name, *buf);
    defer if owned  free(c_str);
    h := dlopen(c_str, flags);
    return cast(Library_Handle) h, h != null;
}

// Tries each candidate library name in order and returns the first that opens.
try_open_library :: (names: [] string, flags: s32 = RTLD_NOW | RTLD_LOCAL) -> Library_Handle, bool {
    for names {
        h, ok := open_library(it, flags);
        if ok  return h, true;
    }
    return cast(Library_Handle) null, false;
}

// Closes a library opened with open_library / try_open_library (safe on null).
close_library :: (lib: Library_Handle) -> bool {
    raw := cast(*void) lib;
    if !raw  return true;
    return dlclose(raw) == 0;
}

// Looks up a symbol by name in `lib` (or in the process when `lib` is null).
get_symbol :: (lib: Library_Handle, name: string) -> *void {
    raw := cast(*void) lib;
    if !raw  raw = RTLD_DEFAULT;
    buf: [512] u8 = ---;
    c_str, owned := temp_c_string(name, *buf);
    defer if owned  free(c_str);
    return dlsym(raw, c_str);
}

// Looks up a symbol and casts it to type T (typically a `#c_call` procedure type).
get_proc :: (lib: Library_Handle, name: string, $T: Type) -> T {
    return cast(T) get_symbol(lib, name);
}

// The last dynamic-linker error message (valid until the next dl* call; empty if none).
last_library_error :: () -> string {
    err := dlerror();
    if !err  return "";
    return to_string(err);
}
