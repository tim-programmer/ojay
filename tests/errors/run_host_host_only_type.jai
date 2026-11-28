// ERROR: #run,host result has type Host_Only, which cannot come back from the host (the program has no such type
// FLAGS: --target aarch64-unknown-linux-gnu
#if CPU == .X64 {  // (the host: these tests run on x86-64)
    Host_Only :: struct { a: int; }
    make :: () -> Host_Only { return .{1}; }
}
H :: #run,host make();
main :: () {}
