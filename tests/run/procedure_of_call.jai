// #procedure_of_call(f(args)): the procedure a call would call (the overload
// it picks, the polymorphic instance it makes), without calling it.
#import "Basic";

describe :: (x: int) -> string { return tprint("int %", x); }
describe :: (x: float) -> string { return tprint("float %", x); }
describe :: (s: string, times := 2) -> string { return tprint("string % x%", s, times); }

square :: (x: $T) -> T { return x * x; }
scaled :: ($K: int, x: int) -> int { return K * x; }

calls := 0;
side_effect :: () -> int { calls += 1; return 5; }

FLOAT_DESCRIBE :: #procedure_of_call(describe(1.5));

main :: () {
    by_int := #procedure_of_call(describe(0));
    print("%\n", by_int(42));
    print("%\n", FLOAT_DESCRIBE(2.5));
    by_string := #procedure_of_call(describe("x"));
    print("%\n", by_string("ab", 3));          // defaults are not part of the value
    print("%\n", type_of(by_string));

    square_u8 := #procedure_of_call(square(cast(u8) 0));
    print("% %\n", square_u8(15), type_of(square_u8));
    triple := #procedure_of_call(scaled(3, 0));   // the instance with K = 3
    print("% %\n", triple(7), type_of(triple));

    p := #procedure_of_call(describe(side_effect()));   // the arguments are not evaluated
    print("% calls %\n", p(9), calls);

    COMPILE_TIME :: #run #procedure_of_call(square(2))(12);
    print("%\n", COMPILE_TIME);
}
