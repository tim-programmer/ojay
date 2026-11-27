// ERROR: no overload of 'f'
f :: (x: int) -> int { return x; }
f :: (x: bool) -> int { return 0; }
main :: () { p := #procedure_of_call(f("s")); }
