// ERROR: cannot use an integer constant as string
// ERRORS: 1
// A procedure with errors is never run at compile time: the #run that calls it
// and the constant it computes are dropped without errors of their own.
compute :: () -> int { x := 1 + "one"; return 2; }
N :: #run compute();
#run compute();
main :: () { a := N + 1; }
