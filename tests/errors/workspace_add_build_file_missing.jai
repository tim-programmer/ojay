// ERROR: add_build_file: cannot open file
#import "Basic";
#import "Compiler";
#run {
    w := compiler_create_workspace("Library");
    add_build_file("no_such_file.jai", w);
}
main :: () {}
