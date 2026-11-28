// ERROR: #assert failed: checked for the host
// ERROR: in #run,host (checked and run again with the host's settings
// FLAGS: --target aarch64-unknown-linux-gnu
check :: () { #assert CPU == .ARM64, "checked for the host"; }
#run,host check();
main :: () {}
