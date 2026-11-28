// ERROR: type mismatch: expected *u8, got string
// Only a string constant (zero-terminated) converts to *u8; a variable needs .data or to_c_string.
#import "POSIX";
main :: () {
    name := "/tmp";
    st: stat_t;
    stat(name, *st);
}
