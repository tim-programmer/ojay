// ERROR: undeclared identifier 'local'
// ERROR: in #run,host (checked and run again with the host's settings
// FLAGS: --target aarch64-unknown-linux-gnu
main :: () {
    local :: 5;
    x := #run,host local * 2;
}
