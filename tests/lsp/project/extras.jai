#import "Basic";

twice :: (x: int) -> int #expand { return x * 2; }
scale :: (value: float, factor: float) -> float { return value * factor; }
identity :: (x: $T) -> T { y := x; return y; }

// Templates that nothing instantiates or expands: their names are known all the same.
first_or :: (items: [] $T, fallback: T) -> T {
    count := items.count;
    if count == 0 return fallback;
    return items[0];
}
log_value :: (v: int) #expand { w := v + 1; print("%\n", w); }
repeat :: (code: Code) #expand { #insert code; #insert code; }

#if CPU == .X64 { ARCH :: "x64"; } else { ARCH :: "other"; }

main :: () {
    n := 3;
    s := "text";
    f := scale(1.5, 2);
    t := twice(n);
    #insert "inserted_value := 42;";
    print("% % % % % %\n", n, s, f, t, inserted_value, ARCH);
    a := identity(1);
    b := identity(2.5);
    repeat(#code { n += 1; });
    plus_one :: #code n + 1;
    k := #insert plus_one;
}
