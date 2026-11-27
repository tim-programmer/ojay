// ERROR: atomic_swap needs an integer or pointer of 1, 2, 4 or 8 bytes
#import "Thread";
Pair :: struct { a, b: s32; }
main :: () { p: Pair; atomic_swap(*p, .{1, 2}); }
