#import "Basic";

twice :: (x: int) -> int #expand { return x * 2; }
scale :: (value: float, factor: float) -> float { return value * factor; }
identity :: (x: $T) -> T { y := x; return y; }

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
}
