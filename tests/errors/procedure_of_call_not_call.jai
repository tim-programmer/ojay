// ERROR: #procedure_of_call expects a call
f :: (x: int) -> int { return x; }
main :: () { p := #procedure_of_call(f); }
