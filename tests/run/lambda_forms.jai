// Lambdas without parentheses (`x => x * 2`), with a block body
// (`(x) => { ... }`), and with untyped parameters bound with `::`, which makes
// a polymorphic procedure (`add :: (a, b) => a + b;`).
#import "Basic";

apply :: (f: (int) -> int, x: int) -> int { return f(x); }

map :: (xs: [] $T, f: (T) -> $R) -> [..] R {
    out: [..] R;
    for xs array_add(*out, f(it));
    return out;
}

each :: (xs: [] int, f: (int)) { for xs f(it); }

add :: (a, b) => a + b;
twice :: x => x * 2;
describe :: (x, label) => { print("%: %\n", label, x); };

main :: () {
    print("%\n", apply(x => x * 2, 3));
    print("%\n", apply((x) => { y := x + 1; return y * y; }, 3));
    print("% % %\n", add(1, 2), add(1.5, 2.0), add(cast(u8) 200, cast(u8) 100));
    print("%\n", twice(21));
    print("%\n", map(int.[1, 2, 3], x => x * 10));
    print("%\n", map(int.[1, 2, 3], x => cast(float) x / 2));
    each(int.[4, 5], (n) => { print("n=%\n", n); });
    f: (int) -> int = n => n - 1;
    print("%\n", f(10));
    describe(7, "seven");
    describe("x", "a string");
}
