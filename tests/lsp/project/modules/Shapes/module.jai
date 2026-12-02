Point :: struct {
    x: int;
    y: int;
}

Square :: struct { side: float; }

area :: (s: Square) -> float { return s.side * s.side; }
