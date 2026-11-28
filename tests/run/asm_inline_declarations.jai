// #asm registers declared where they are first used (`mov t:, x`: a gpr;
// `t: vec`, `=== reg` may follow), and #bytes (raw instruction bytes).
// SKIP: aarch64
#import "Basic";

#if CPU == .X64  Word :: s64;
else             Word :: s32;

// t is declared inline: x * 3.
triple :: (x: Word) -> Word {
    y := x;
    #if CPU == .X64 {
        #asm {
            mov t:, y
            add y, t
            add y, t
        }
    } else #if CPU == .ARM32 {
        #asm {
            mov t:, y
            add y, y, t
            add y, y, t
        }
    } else {
        #asm {
            mv t:, y
            add y, y, t
            add y, y, t
        }
    }
    return y;
}

// An inline declaration with a type and a pinned register.
quotient :: (a: Word, b: Word) -> Word {
    q := a;
    d := b;
    #if CPU == .X64 {
        #asm {
            q === a;
            xor r: gpr === d, r
            div d
        }
    } else #if CPU == .ARM32 {
        #asm {
            udiv t: gpr === r3, q, d
            mov q, t
        }
    } else {
        #asm {
            div t: gpr === a3, q, d
            mv q, t
        }
    }
    return q;
}

// #bytes: a no-op instruction written as its encoding (named constants allowed).
NOP_LOW :: 0x00;
add_one :: (x: Word) -> Word {
    y := x;
    #if CPU == .X64 {
        #asm {
            #bytes 0x90           // nop
            #bytes 0x0f, 0x1f, NOP_LOW  // nop dword ptr [rax]
            inc y
        }
    } else #if CPU == .ARM32 {
        #asm {
            #bytes NOP_LOW, 0xbf  // nop (Thumb: 0xbf00, little-endian)
            add y, y, #1
        }
    } else {
        #asm {
            #bytes 0x01, NOP_LOW  // c.nop
            addi y, y, 1
        }
    }
    return y;
}

#if CPU != .RISCV32 {
    twice :: (f: float32) -> float32 {
        x := f;
        #if CPU == .X64 {
            #asm {
                movss v: vec, x
                addss x, v
            }
        } else {
            #asm {
                vmov.f32 v: vec, x
                vadd.f32 x, x, v
            }
        }
        return x;
    }
} else {
    twice :: (f: float32) -> float32 { return f * 2; }
}

main :: () {
    print("% %\n", triple(14), triple(-5));
    print("%\n", quotient(100, 7));
    print("%\n", add_one(41));
    print("%\n", twice(1.25));
}
