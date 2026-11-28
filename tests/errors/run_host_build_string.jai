// ERROR: add_build_string: #run,host code cannot add code to the program
// FLAGS: --target aarch64-unknown-linux-gnu
#import "Compiler";
#run,host add_build_string("x :: 1;");
main :: () {}
