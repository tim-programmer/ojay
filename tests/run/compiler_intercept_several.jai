// Module Compiler: intercepting several workspaces at once. A plain #run
// makes two workspaces and intercepts both: compiler_wait_for_message takes
// turns between them (message.workspace says whose), and the loop ends once
// both have sent COMPLETE. Then a #run,stallable intercepts the current
// workspace together with a third one. The main program links with the
// workspaces' objects and calls what each exports.
// LINK_OBJECT: compiler_intercept_several_a
// LINK_OBJECT: compiler_intercept_several_b
// LINK_OBJECT: compiler_intercept_several_c
// COMPILE_OUTPUT: a: phase ALL_SOURCE_CODE_PARSED
// COMPILE_OUTPUT: b: phase ALL_SOURCE_CODE_PARSED
// COMPILE_OUTPUT: a: typechecked value
// COMPILE_OUTPUT: a: typechecked from_a
// COMPILE_OUTPUT: b: typechecked value
// COMPILE_OUTPUT: b: typechecked from_b
// COMPILE_OUTPUT: a: phase TYPECHECKED_ALL_WE_CAN
// COMPILE_OUTPUT: b: phase TYPECHECKED_ALL_WE_CAN
// COMPILE_OUTPUT: a: phase ALL_TARGET_CODE_BUILT
// COMPILE_OUTPUT: a: phase PRE_WRITE_EXECUTABLE
// COMPILE_OUTPUT: b: typechecked extra
// COMPILE_OUTPUT: a: phase POST_WRITE_EXECUTABLE
// COMPILE_OUTPUT: b: phase TYPECHECKED_ALL_WE_CAN
// COMPILE_OUTPUT: a: complete
// COMPILE_OUTPUT: b: phase ALL_TARGET_CODE_BUILT
// COMPILE_OUTPUT: b: phase PRE_WRITE_EXECUTABLE
// COMPILE_OUTPUT: b: phase POST_WRITE_EXECUTABLE
// COMPILE_OUTPUT: b: complete
// COMPILE_OUTPUT: after both: COMPLETE (workspace 2)
// COMPILE_OUTPUT: c: phase ALL_SOURCE_CODE_PARSED
// COMPILE_OUTPUT: c: typechecked from_c
// COMPILE_OUTPUT: c: phase TYPECHECKED_ALL_WE_CAN
// COMPILE_OUTPUT: main: first phase ALL_SOURCE_CODE_PARSED
// COMPILE_OUTPUT: c: phase ALL_TARGET_CODE_BUILT
// COMPILE_OUTPUT: c: phase PRE_WRITE_EXECUTABLE
// COMPILE_OUTPUT: c: phase POST_WRITE_EXECUTABLE
// COMPILE_OUTPUT: c: complete
// COMPILE_OUTPUT: main: complete
#import "Basic";
#import "Compiler";

from_a :: () -> s32 #foreign;
from_b :: () -> s32 #foreign;
from_c :: () -> s32 #foreign;

made :: (name: string) -> Workspace #compiler {
    w := compiler_create_workspace(name);
    options := get_build_options(w);
    options.output_executable_name = tprint("compiler_intercept_several_%", name);
    set_build_options(options, w);
    return w;
}

describe :: (message: *Message, names: [] string) #compiler {
    name := names[message.workspace - 1];
    if message.kind == {
        case .PHASE;
            print("%: phase %\n", name, (cast(*Message_Phase) message).phase);
        case .TYPECHECKED;
            for (cast(*Message_Typechecked) message).declarations
                if it.expression.name == "value" || it.expression.name == "extra" || it.expression.name.count == 6  // (from_x)
                    print("%: typechecked %\n", name, it.expression.name);
        case .COMPLETE;
            print("%: complete\n", name);
    }
}

#run {
    a := made("a");
    b := made("b");
    names := string.["main", "a", "b", "c"];
    compiler_begin_intercept(a);
    compiler_begin_intercept(b);
    add_build_string("value :: 1; from_a :: () -> s32 #c_call #program_export \"from_a\" { return value; }", a);
    add_build_string("value :: 20; from_b :: () -> s32 #c_call #program_export \"from_b\" { return value + extra; }", b);
    complete := 0;
    while complete < 2 {
        message := compiler_wait_for_message();
        describe(message, names);
        if message.kind == .TYPECHECKED && message.workspace == b {
            // (added while both are compiled: from_b's body waits for it)
            for (cast(*Message_Typechecked) message).declarations
                if it.expression.name == "value"
                    add_build_string("extra :: 300;", b);
        }
        if message.kind == .COMPLETE  complete += 1;
    }
    message := compiler_wait_for_message();
    print("after both: % (workspace %)\n", message.kind, message.workspace);
    compiler_end_intercept(a);
    compiler_end_intercept(b);
}

#run,stallable {
    c := made("c");
    names := string.["main", "a", "b", "c"];
    compiler_begin_intercept(get_current_workspace());
    compiler_begin_intercept(c);
    add_build_string("from_c :: () -> s32 #c_call #program_export \"from_c\" { return 4000; }", c);
    complete := 0;
    seen_main := false;
    while complete < 2 {
        message := compiler_wait_for_message();
        if message.workspace == get_current_workspace() && message.kind == .PHASE && !seen_main {
            seen_main = true;
            print("main: first phase %\n", (cast(*Message_Phase) message).phase);
        }
        if message.workspace != get_current_workspace()  describe(message, names);
        if message.kind == .COMPLETE {
            if message.workspace == get_current_workspace()  print("main: complete\n");
            complete += 1;
        }
    }
    compiler_end_intercept(c);
    compiler_end_intercept(get_current_workspace());
}

main :: () {
    print("% % %\n", from_a(), from_b(), from_c());
}
