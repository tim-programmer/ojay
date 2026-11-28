// ERROR: add_build_string: 7 is not a workspace made by compiler_create_workspace
#import "Basic";
#import "Compiler";
#run add_build_string("x :: 1;", 7);
main :: () {}
