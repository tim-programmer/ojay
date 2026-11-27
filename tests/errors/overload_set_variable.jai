// ERROR: variable cannot have type overloads of ((s64) -> s64, (float32) -> float32) (only Type values describe it
f :: (x: int) -> int { return x; }
f :: (x: float) -> float { return x; }
main :: () { v: type_of(f); }
