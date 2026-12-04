// End-to-end test of tools/c2jai.py against sample.h + sample.c.
// SKIP: arm32
// SKIP: riscv
#import "Basic";

#load "sample_h.jai";

jai_transform :: (pt: SamplePoint, scale: s32) -> s32 #c_call {
    return (pt.x + pt.y) * scale;
}

main :: () {
    // Macro constants
    print("macros: % % % % %\n", SAMPLE_MAGIC, SAMPLE_NEG, SAMPLE_FLAGS_AB, cast(s32) (SAMPLE_SCALE * 10.0), SAMPLE_GREETING);

    // Enum + using
    k: SampleKind = .SAMPLE_INT;
    print("enum: % %\n", cast(s32) k, cast(s32) SAMPLE_ERR);

    // Struct by value
    p := sample_add_points(.{3, 4}, .{10, 20});
    print("point: % %\n", p.x, p.y);

    // Complex struct with anonymous union + nested anon struct + bitfields
    pkt: SamplePacket;
    pkt.tag = 5;
    pkt.kind = .SAMPLE_INT;
    pkt.i = 1000;
    // Bitfield word: bits_a (4 bits) = 3, bits_b (12 bits) = 20, bits_c (16 bits) = 300
    pkt._bitfield_0 = cast(u32) (3 | (20 << 4) | (300 << 16));
    pkt.pt = p;
    print("pkt int: %\n", sample_inspect_packet(*pkt));

    pkt.kind = .SAMPLE_NONE;
    pkt.lo = 11;
    pkt.hi = 22;
    print("pkt anon: %\n", sample_inspect_packet(*pkt));

    // Callback function pointer
    print("apply: %\n", sample_apply(jai_transform, p, 3));

    // Variadic function & variadic function pointer
    print("var: %\n", sample_sum_var(4, 1, 2, 3, 4));
    vfn := sample_get_var_fn();
    print("vfn: %\n", vfn(3, 10, 20, 30));

    // Opaque pointer
    o := sample_make_opaque(4242);
    print("opaque: %\n", sample_read_opaque(o));

    // #elsewhere global variable
    print("global before: %\n", sample_global_counter);
    sample_bump_global(23);
    print("global after: %\n", sample_global_counter);
    sample_global_counter = 500;
    print("global set: %\n", sample_global_counter);
}
