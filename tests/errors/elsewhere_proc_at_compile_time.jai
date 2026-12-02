// ERROR: cannot call #elsewhere procedure
f :: () -> int #elsewhere;
N :: #run f();
main :: () {}
