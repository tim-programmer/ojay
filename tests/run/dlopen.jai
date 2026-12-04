// Dynamic shared-library loading via POSIX dlopen/dlsym/dlclose/dlerror and
// the on-disk Dynamic_Library module (Linux on x86-64 and AArch64).
// SKIP: static
// SKIP: arm32
// SKIP: riscv
#import "Basic";
#import "POSIX";
DL :: #import "Dynamic_Library";

Unary_F64 :: #type (x: float64) -> float64 #c_call;

main :: () {
    // Direct POSIX dlopen / dlsym / dlclose
    raw := dlopen("libm.so.6", RTLD_NOW | RTLD_LOCAL);
    assert(raw != null, "dlopen libm.so.6 failed");
    p_cos := cast(Unary_F64) dlsym(raw, "cos");
    assert(p_cos != null);
    print("posix cos(0)=%\n", cast(s64) p_cos(0.0));
    print("posix dlclose=%\n", dlclose(raw));

    // Dynamic_Library module: try_open_library, get_proc, get_symbol, close_library
    lib, ok := DL.try_open_library(.["libojay_does_not_exist.so.99", "libm.so.6"]);
    print("dl open=%\n", ok);
    assert(ok);
    defer assert(DL.close_library(lib));

    p_sqrt := DL.get_proc(lib, "sqrt", Unary_F64);
    assert(p_sqrt != null);
    print("dl sqrt(81)=%\n", cast(s64) p_sqrt(81.0));

    // Missing symbol
    missing := DL.get_symbol(lib, "ojay_no_such_symbol_xyz");
    print("missing sym=% has err=%\n", missing == null, DL.last_library_error().count > 0);

    // Missing library
    bad, bad_ok := DL.open_library("libojay_definitely_missing_12345.so");
    print("missing lib=% has err=%\n", !bad_ok, DL.last_library_error().count > 0);
    print("close null=%\n", DL.close_library(bad));
}
