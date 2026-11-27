// get_command_line_arguments() and Jai's __command_line_arguments (C strings): on Linux from argv, on the boards from semihosting (SYS_GET_CMDLINE).
// COMPILE_OUTPUT: at compile time: 0
// ARGS: one "two words" 3 ""
// SKIP: uart
#import "Basic";

main :: () {
    args := get_command_line_arguments();
    print("count: %\n", args.count);
    exe := args[0];
    print("program name ends in .exe: %\n", exe.count > 4 && exe[exe.count - 4] == #char ".");
    for args {
        if it_index == 0  continue;
        print("[%] '%' (% bytes)\n", it_index, it, it.count);
    }
    again := get_command_line_arguments();
    print("same array: %\n", again.data == args.data);
    // The Preload's global: the same arguments as C strings.
    print("global count: %\n", __command_line_arguments.count);
    for __command_line_arguments {
        if it_index == 0  continue;
        s := to_string(it);
        print("[%] '%' same text: %\n", it_index, s, s == args[it_index]);
    }
    #run print("at compile time: %\n", __command_line_arguments.count);
}
