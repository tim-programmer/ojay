// ERROR: expected Shape (declared at
// ERROR: in the instance of module "Configured" imported with arguments
A :: #import "Configured"(COUNT = 2);
B :: #import "Configured";
main :: () { a: A.Shape; b: B.Shape = a; }
