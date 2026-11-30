// FLAGS: --target thumbv8m.main-none-eabihf --os freertos
// ERROR: the File module needs Linux (the C library) or a debugger's semihosting (bare metal)
#import "File";
main :: () {}
