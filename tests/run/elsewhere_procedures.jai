// #elsewhere procedures: defined in another object (parts/elsewhere_library.jai),
// called with ojay's calling convention.
// LINK_JAI: parts/elsewhere_library.jai
#import "Basic";

Point :: struct { x, y: float64; z: int; }

scale :: (p: Point, k: float64) -> Point, string #elsewhere "lib_scale";
sum :: (values: [] int, extra := 0) -> int #elsewhere;

main :: () {
    q, what := scale(.{1, 2, 3}, 2.5);
    print("% %\n", q, what);
    f := scale;  // as a procedure value too
    r := f(q, 2);
    print("%\n", r);
    print("% %\n", sum(int.[1, 2, 3]), sum(int.[4, 5], extra = 100));
}
