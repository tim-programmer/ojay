// ERROR: undeclared identifier 'missing'
// ERROR: in the expansion of macro 'twice'
// ERRORS: 1
// An error in a macro's body is reported once, not at each expansion.
twice :: (x: int) -> int #expand { return x * missing; }
main :: () {
    a := twice(1);
    b := twice(2);
    c := twice(3);
}
