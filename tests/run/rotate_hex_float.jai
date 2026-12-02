// Rotate operators <<< and >>> (and <<<= / >>>=), and 0h float bit-pattern literals.
#import "Basic";

ROT :: cast(u8) 0x81 <<< 1;  // folded at compile time: 0x03

main :: () {
    a: u32 = 0x8000_0001;
    print("% %\n", a <<< 4, a >>> 4);     // 24 402653184
    n := 36;
    print("%\n", a <<< n);                // the amount is taken modulo the width: 24
    b: u8 = 0x81;
    b <<<= 1;
    c: u8 = 0x81;
    c >>>= 1;
    print("% % %\n", b, c, ROT);          // 3 192 3
    s: s16 = -2;
    print("%\n", s >>> 1);                // the bits rotate: 0x7FFF = 32767
    x: u64 = 1;
    print("%\n", x >>> 1 == 0x8000_0000_0000_0000);
    #run print("% %\n", cast(u32) 0x8000_0001 <<< 4, cast(u8) 0x81 >>> 1);

    f := 0h3F80_0000;   // 8 hex digits: a float32
    d := 0h400921FB54442D18;  // 16: a float64
    h := 0h3c00;        // 4: a float16's bits, as a float32
    print("% % %\n", f, d, h);
    print("% % %\n", type_of(f), type_of(d), type_of(h));
    print("%\n", 0hBF80_0000 + 0.5);
}
// COMPILE_OUTPUT: 24 192
