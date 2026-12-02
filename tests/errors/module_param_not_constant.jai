// ERROR: a module parameter's value must be a compile-time constant
v := 3;
C :: #import "Configured"(COUNT = v);
main :: () { s: C.Shape; }
