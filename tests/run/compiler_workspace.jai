// compiler_create_workspace: a metaprogram makes a second workspace, fills it
// with add_build_string and add_build_file, names its output with
// set_build_options, and the compiler writes it as a second object file next
// to the main one. The test links both: the main program calls the
// library's #program_export procedures.
// LINK_OBJECT: compiler_workspace_lib
// COMPILE_OUTPUT: current workspace 1, created 2
// COMPILE_OUTPUT: library output: compiler_workspace_lib
// COMPILE_OUTPUT: compiling workspace 2
#import "Basic";
#import "Compiler";

lib_square :: (x: s32) -> s32 #foreign;
lib_greet :: (n: s32) -> s32 #foreign;

#run {
    w := compiler_create_workspace("Library");
    print("current workspace %, created %\n", get_current_workspace(), w);
    options := get_build_options(w);
    options.output_executable_name = "compiler_workspace_lib";
    set_build_options(options, w);
    add_build_string("lib_square :: (x: s32) -> s32 #c_call #program_export \"lib_square\" { return x * x; }", w);
    add_build_file("modules/workspace_part.jai", w);
    add_build_string("#import \"Compiler\"; #run print(\"compiling workspace %\\n\", get_current_workspace());", w);
    print("library output: %\n", get_build_options(w).output_executable_name);
}

main :: () {
    print("%\n", lib_square(7));
    print("%\n", lib_greet(21));
}
