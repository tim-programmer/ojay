// ERROR: #procedure_of_call of an #expand macro
twice :: (x: int) -> int #expand { return x * 2; }
main :: () { p := #procedure_of_call(twice(1)); }
