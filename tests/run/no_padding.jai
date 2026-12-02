// `struct #no_padding`: members packed with no gaps, accessed at any address.
#import "Basic";

Packed :: struct #no_padding {
    a: u8;
    b: u32;
    c: u16;
    d: float64;
}
Inner :: struct #no_padding { x: u8; y: s64; }
Outer :: struct { p: u8; i: Inner; q: u32; }   // Inner has alignment 1 here
Vec :: struct { x, y: float32; }
Tagged :: struct #no_padding { tag: u8; v: Vec; }
Wide :: struct #no_padding { a: u8; b: u64 #align 4; }  // a member's own #align still counts

#run {
    p: Packed;
    p.b = 0xDEAD_BEEF;
    p.d = 2.5;
    print("% % %\n", size_of(Packed), p.b, p.d);
}

main :: () {
    print("% % % %\n", size_of(Packed), size_of(Outer), size_of(Tagged), size_of(Wide));
    ps: [3] Packed;
    for * ps {
        it.a = xx it_index;
        it.b = 0x1000_0000 + cast(u32) it_index;
        it.c = 7;
        it.d = 1.5 * cast(float64) it_index;
    }
    for ps print("% % % %\n", it.a, it.b, it.c, it.d);
    o: Outer;
    o.i.y = -5;
    o.q = 9;
    print("% %\n", o.i.y, o.q);
    t := Tagged.{1, .{3, 4}};
    v := t.v;
    t.v.y += 1;
    print("% % %\n", v.x, t.v.y, t.tag);
    copy := ps[1];
    print("%\n", copy);
    info := type_info(Packed);
    print("% %\n", info.textual_flags & .NO_PADDING != 0, info.members[1].offset_in_bytes);
}
// COMPILE_OUTPUT: 15 3735928559 2.5
