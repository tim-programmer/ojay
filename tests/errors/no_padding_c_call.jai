// ERROR: a #no_padding struct is not passed by value to C (pass a pointer to it)
P :: struct #no_padding { a: u8; b: u32; }
f :: (p: P) #foreign;
main :: () { p: P; f(p); }
