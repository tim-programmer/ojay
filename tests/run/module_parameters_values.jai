// Imports of a module whose parameters have the same values share one
// instance, however the arguments are written (also the defaults).
#import "Basic";

TWO :: 2;
A :: #import "Valued"(N = 2);
B :: #import "Valued"(N = 1 + 1);
C :: #import "Valued"(N = TWO, NAME = "m");   // NAME's default, written out
D :: #import "Valued";
E :: #import "Valued"(N = 3);                 // N's default

main :: () {
    a: A.Buffer;
    b: B.Buffer = a;   // the same type
    c: C.Buffer = b;
    d: D.Buffer;
    e: E.Buffer = d;
    A.bump();
    B.bump();
    print("% % %\n", C.bump(), D.bump(), E.bump());
    print("% % %\n", A.N, D.N, D.DEFAULT_N);
}
// COMPILE_OUTPUT: instance N=3 NAME=m
// COMPILE_OUTPUT: instance N=2 NAME=m
