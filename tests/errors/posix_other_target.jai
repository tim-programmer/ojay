// ERROR: the POSIX module is for Linux on x86-64 (its struct layouts and constants are that target's)
// FLAGS: --target aarch64-unknown-linux-gnu
#import "POSIX";
main :: () { getpid(); }
