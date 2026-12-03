// ERROR: type mismatch: s64 + string
// ERROR: undeclared identifier 'Missing_Type'
// ERROR: undeclared identifier 'undefined_global'
// ERROR: type mismatch: expected s64, got string
// ERROR: undeclared identifier 'undefined_proc'
// ERROR: cannot use a float constant as s64
// ERRORS: 7
// Error recovery: every error is reported (in order of place), and the uses of
// what failed (G, Point, b, p) make no errors of their own.
Point :: struct { x: int; y: Missing_Type; }
broken :: (a: int) -> int { return a + "x"; }
G :: undefined_global + 1;
main :: () {
    a := 1;
    b := a + "two";
    c := b * 2;
    d: int = "str";
    e := G;
    p: Point;
    p.x = 3;
    undefined_proc(a);
    f := a;
    f += 1.5;
}
