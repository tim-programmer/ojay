// ERROR: #compile_time is only allowed inside a procedure
X :: #compile_time;
main :: () { b := X; }
