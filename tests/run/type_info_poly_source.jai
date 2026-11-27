// The members of a polymorphic struct's polymorph_source_struct: member types
// that use the parameters are described with Type_Info_Polymorphic_Variable
// (as type_of describes a polymorphic procedure); the others are as in an
// instance. Offsets depend on the parameters, so they are -1.
#import "Basic";

Box :: struct ($T: Type) { value: T; }

Holder :: struct ($T: Type, $N: int) @Container {
    count: int;
    first: T @Primary;
    next: *T;
    items: [] T;
    fixed: [4] T;
    sized: [N] T;
    apply: (T, int) -> *T;
    box: Box(T);
    using extra: struct { flag: bool; };
    total := N;
}

show :: (info: *Type_Info_Struct) {
    print("% (% members%):\n", info.name, info.members.count, ifx info.notes.count then tprint(", @%", info.notes[0]) else "");
    for info.members {
        print("  %: %", it.name, cast(Type) it.type);
        if it.type.type == .POLYMORPHIC_VARIABLE  print(" (polymorphic variable %)", (cast(*Type_Info_Polymorphic_Variable) it.type).name);
        if it.offset_in_bytes != -1  print(" at %", it.offset_in_bytes);
        for note: it.notes  print(" @%", note);
        print("\n");
    }
}

main :: () {
    a := type_info(Holder(float32, 3));
    b := type_info(Holder(u8, 10));
    print("same source: %\n", a.polymorph_source_struct == b.polymorph_source_struct);
    show(a.polymorph_source_struct);
    print("instance: % has % members, first at %\n", a.name, a.members.count, a.members[1].offset_in_bytes);
    source :: #run type_info(Box(int)).polymorph_source_struct;
    print("at compile time: % % %\n", source.name, source.members[0].name, cast(Type) source.members[0].type);
}
