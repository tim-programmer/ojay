// ERROR: compiler_begin_intercept: workspace 2 is intercepted (one at a time; call compiler_end_intercept first)
#import "Compiler";

#run {
    a := compiler_create_workspace();
    b := compiler_create_workspace();
    compiler_begin_intercept(a);
    compiler_begin_intercept(b);
}

main :: () {}
