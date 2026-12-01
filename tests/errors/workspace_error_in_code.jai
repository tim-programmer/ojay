// ERROR: <workspace Library, build string 1>:1:29: error: undeclared identifier 'missing'
// ERROR: note: in workspace 2 ("Library"), made by compiler_create_workspace at /
// ERROR: workspace_error_in_code.jai:7
#import "Basic";
#import "Compiler";
#run {
    w := compiler_create_workspace("Library");
    add_build_string("f :: () -> int { return 1 + missing; } main :: () { f(); }", w);
}
main :: () {}
