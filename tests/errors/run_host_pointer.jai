// ERROR: #run,host result has type *s64, which cannot come back from the host (a pointer into the host's compile-time memory
// FLAGS: --target aarch64-unknown-linux-gnu
// (Cross-compiling: compiling for the host itself, #run,host is a plain #run, which bakes the memory.)
#import "Basic";
P :: #run,host New(int);
main :: () {}
