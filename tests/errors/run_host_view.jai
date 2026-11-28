// ERROR: #run,host result's sizes has type []s64, which cannot come back from the host (an array view or dynamic array points to memory of the host's run
// FLAGS: --target aarch64-unknown-linux-gnu
#import "Basic";
Table :: struct { name: string; sizes: []int; }
make :: () -> Table { t: Table; t.sizes = NewArray(2, int); return t; }
T :: #run,host make();
main :: () {}
