// ERROR: #procedure_of_call needs a call of a named procedure, not of a procedure value
f :: (x: int) -> int { return x; }
main :: () { g := f; p := #procedure_of_call(g(1)); }
