// #compile_time (true in code that runs at compile time), #caller_code (a
// macro's call as Code) and #filepath (this file's directory).
#import "Basic";
#import "Compiler";
#import "Program_Print";
#import "String";

where :: () -> string {
    if #compile_time return "compile time";
    return "run time";
}
WHERE :: #run where();

show :: (x: int, code := #caller_code) #expand {
    print("% = %\n", #run expression_to_string(compiler_get_nodes(code)), x);
}

check :: (value: bool, code := #caller_code) #expand {
    if !value print("failed: %\n", #run expression_to_string(compiler_get_nodes(code)));
}

main :: () {
    print("% / %\n", WHERE, where());
    a := 20;
    show(a * 2 + 1);
    show(a);
    check(a > 100);
    check(a > 1);
    dir := #filepath;
    print("%\n", ends_with(dir, "/run/"));
}
