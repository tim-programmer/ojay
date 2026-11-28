// ERROR: add_build_string: the program's code is already generated (after the ALL_TARGET_CODE_BUILT phase)
#import "Basic";
#import "Compiler";
#run,stallable {
    w := get_current_workspace();
    compiler_begin_intercept(w);
    while true {
        message := compiler_wait_for_message();
        if message.kind == .PHASE && (cast(*Message_Phase) message).phase == .ALL_TARGET_CODE_BUILT
            add_build_string("late :: 1;");
        if message.kind == .COMPLETE  break;
    }
    compiler_end_intercept(w);
}
main :: () {}
