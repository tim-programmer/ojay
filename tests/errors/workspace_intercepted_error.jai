// ERROR: <workspace Broken, build string 1>:1:25: error: undeclared identifier 'missing'
// ERROR: note: in workspace 2 ("Broken"), made by compiler_create_workspace at
#import "Compiler";

#run {
    w := compiler_create_workspace("Broken");
    compiler_begin_intercept(w);
    add_build_string("f :: () -> int { return missing; }", w);
    while true {
        message := compiler_wait_for_message();
        if message.kind == .COMPLETE  break;
    }
    compiler_end_intercept(w);
}

main :: () {}
