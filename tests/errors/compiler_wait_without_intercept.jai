// ERROR: call compiler_begin_intercept(w) first
#import "Compiler";
#run,stallable { m := compiler_wait_for_message(); }
main :: () {}
