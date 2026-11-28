// ERROR: set_build_options: output_executable_name 'out/lib' has a '/' (the directory is output_path)
#import "Basic";
#import "Compiler";
#run {
    w := compiler_create_workspace();
    options := get_build_options(w);
    options.output_executable_name = "out/lib";
    set_build_options(options, w);
}
main :: () {}
