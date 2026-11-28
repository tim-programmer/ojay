// A module for compiler_message_bodies.jai: its top-level declarations come
// in .TYPECHECKED messages too.
#import "Basic";

Square :: struct { side: int; }
area :: (s: Square) -> int { return s.side * s.side; }
SIDES :: 4;
