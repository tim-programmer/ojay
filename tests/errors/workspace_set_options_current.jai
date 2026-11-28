// ERROR: set_build_options: the current workspace's output is given on the command line (-o)
#import "Basic";
#import "Compiler";
#run {
    options := get_build_options();
    options.output_executable_name = "other";
    set_build_options(options, get_current_workspace());
}
main :: () {}
