// ERROR: #bytes: 'x' is not a named integer constant
f :: () { x := 1; #asm { #bytes x } }
main :: () { f(); }
