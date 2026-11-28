// Loaded into the second workspace of compiler_workspace.jai (add_build_file).
#import "Basic";

lib_greet :: (n: s32) -> s32 #c_call #program_export "lib_greet" {
    push_context .{} { print("hello % from the library workspace\n", n); }
    return n * 2;
}
