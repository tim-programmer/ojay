// FLAGS: --target thumbv8m.main-none-eabihf
// ERROR: the SDL3 module is for Linux on x86-64 and AArch64
#import "SDL3";

main :: () {}
