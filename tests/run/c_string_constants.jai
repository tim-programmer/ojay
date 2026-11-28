// A string constant is zero-terminated, so it converts to *u8 for C
// (#foreign); a string variable needs .data (of a constant) or to_c_string.
#import "Basic";

c_length :: (s: *u8) -> s64 #foreign;

GREETING :: "hello";

main :: () {
    print("%\n", c_length("abc"));
    print("%\n", c_length(GREETING));
    print("%\n", c_length(""));
    p: *u8 = "constant";
    print("%\n", c_length(p));
    s := "variable";
    print("%\n", c_length(to_c_string(s)));
}
