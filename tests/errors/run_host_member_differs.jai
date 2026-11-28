// ERROR: #run,host result has type Sample, which cannot come back from the host (member word has type s32 on the target
// FLAGS: --target thumbv8m.main-none-eabihf
// Word is decided separately for the host (64-bit) and the target (32-bit).
#if size_of(*void) == 8  Word :: s64;
else                     Word :: s32;
Sample :: struct { word: Word; }
S :: #run,host Sample.{1};
main :: () {}
