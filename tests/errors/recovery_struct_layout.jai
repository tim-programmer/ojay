// ERROR: undeclared identifier 'Unknown'
// ERRORS: 1
// A struct whose layout fails is reported once; its uses are dropped.
S :: struct { a: int; b: Unknown; }
make :: () -> S { s: S; s.a = 1; return s; }
main :: () { s := make(); t: S; t.a = s.a; }
