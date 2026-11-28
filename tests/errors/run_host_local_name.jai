// ERROR: #run,host cannot use 'size' here: it is declared inside the procedure (or struct)
// ERROR: sees only the declarations outside procedures
// FLAGS: --target aarch64-unknown-linux-gnu
size :: 4;
main :: () {
    size :: 5;
    x := #run,host size * 2;
}
