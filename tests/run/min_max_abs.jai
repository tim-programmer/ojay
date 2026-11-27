// min, max (Basic and Math) and abs (Math) are polymorphic Jai procedures,
// one declaration shared by both modules, so importing both is not ambiguous.
#import "Basic";
#import "Math";

Id :: #type,distinct s32;

// A user overload for another type sits beside them.
Pair :: struct { a, b: int; }
max :: (x: Pair, y: Pair) -> Pair { return .{max(x.a, y.a), max(x.b, y.b)}; }

main :: () {
    x: s32 = 5;
    y: s32 = min(3, x);            // the constant takes x's type
    z: s32 = max(x, 3);
    print("% % % %\n", y, z, type_of(min(3, x)), type_of(min(1, 2)));
    f := min(1, 2.5);              // constants only: float if one is a float
    print("% %\n", f, type_of(f));
    u: u8 = 200;
    print("% %\n", max(u, 100), type_of(max(u, 100)));
    print("% % % %\n", abs(-7), abs(-2.5), abs(cast(u8) 3), abs(x - 9));
    a: Id = 4;
    b: Id = 9;
    print("% %\n", max(a, b), type_of(max(a, b)));
    p := max(Pair.{1, 8}, Pair.{5, 2});
    print("% %\n", p.a, p.b);
    print("%\n", min(-0.5, 0.25) + max(1.5, -3.0));
    print("%\n", #run max(2, 8) * abs(-3));
}
