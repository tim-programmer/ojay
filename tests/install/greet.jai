#import "Basic";

c_twice :: (x: s32) -> s32 #foreign app;
app :: #system_library "libc";   // (the program's own C function, at link time)

jai_sum_squares :: (n: s32) -> s32 #c_call #program_export "jai_sum_squares" {
    total: s32;
    for 1..n  total += it * it;
    return total;
}

// (print needs no context, so a #c_call procedure may use it.)
jai_greet :: (who: *u8) #c_call #program_export "jai_greet" {
    name: string;
    name.data = who;
    while who[name.count]  name.count += 1;
    print("Jai: hello from %, c_twice(21) = %\n", name, c_twice(21));
}
