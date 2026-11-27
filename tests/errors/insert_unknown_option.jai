// ERROR: #insert (skip = ...): unknown option (the options are remove, break and continue)
#import "Basic";
L :: struct { n: int; }
for_expansion :: (l: L, body: Code, flags: For_Flags) #expand {
    for i: 0..l.n - 1 {
        `it := i;
        `it_index := i;
        #insert (skip = { continue; }) body;
    }
}
main :: () { for L.{3}  print("%\n", it); }
