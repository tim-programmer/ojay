// ERROR: the POSIX module is for Linux on x86-64 and AArch64 (its struct layouts and constants are those targets')
// FLAGS: --target riscv64-unknown-linux-gnu
#import "POSIX";
main :: () { getpid(); }
