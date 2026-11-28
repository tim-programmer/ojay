// A metaprogram that stops reading a workspace's messages early
// (compiler_end_intercept after the first .TYPECHECKED): the compiler
// finishes the workspace afterwards, including what was added meanwhile,
// and writes its object file.
// LINK_OBJECT: compiler_intercept_partial_lib
// COMPILE_OUTPUT: first declaration: base_value
#import "Basic";
#import "Compiler";

partial_value :: () -> s32 #foreign;

#run {
    w := compiler_create_workspace();
    options := get_build_options(w);
    options.output_executable_name = "compiler_intercept_partial_lib";
    set_build_options(options, w);
    add_build_string("base_value :: 40;", w);
    compiler_begin_intercept(w);
    while true {
        message := compiler_wait_for_message();
        if message.kind == .TYPECHECKED {
            tc := cast(*Message_Typechecked) message;
            print("first declaration: %\n", tc.declarations[0].expression.name);
            break;
        }
    }
    add_build_string("partial_value :: () -> s32 #c_call #program_export \"partial_value\" { return base_value + 2; }", w);
    compiler_end_intercept(w);
}

main :: () {
    print("%\n", partial_value());
}
