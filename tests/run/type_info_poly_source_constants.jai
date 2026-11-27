// The constants of a polymorphic struct's polymorph_source_struct, at their
// places among the members (flag CONSTANT): typed constants and procedures
// are described with the parameters as Type_Info_Polymorphic_Variables,
// untyped ones have the instance's type, type constants are Types.
#import "Basic";

Ring :: struct ($T: Type, $N: int) {
    SIZE :: N * 2;
    Element :: T;
    EMPTY : T : 0;
    items: [SIZE] T;
    make :: (first: T, rest: ..T) -> Ring(T, N) { r: Ring(T, N); return r; }
    count: int;
    get :: (r: *Ring(T, N), i: int) -> T { return r.items[i]; }
    LIMIT : int : N;
}

main :: () {
    source := type_info(Ring(float64, 4)).polymorph_source_struct;
    print("% has % members\n", source.name, source.members.count);
    for source.members {
        print("  %: %", it.name, cast(Type) it.type);
        if it.flags & .CONSTANT  print(" (constant)");
        print("\n");
    }
    instance := type_info(Ring(u8, 2));
    print("instance: % %\n", instance.members[2].name, cast(Type) instance.members[2].type);
}
