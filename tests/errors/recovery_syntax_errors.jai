// ERROR: expected an expression, found ';'
// ERROR: expected ')', found ';'
// ERROR: expected ';' after declaration, found 'y'
// ERROR: expected a declaration at top level, found '}'
// ERRORS: 6
// Error recovery in the parser: each statement that does not parse is
// skipped, and the next one is read; nothing is checked after a syntax error.
helper :: (a: int) -> int {
    b := a + ;
    if a > 2 { c := (a; }
    return b + undefined_name;   // (not checked: there are syntax errors)
}
main :: () {
    x := 1
    y := 2;
}
}
last :: () { z := ; }
other :: () { w := .{1, 2; }
