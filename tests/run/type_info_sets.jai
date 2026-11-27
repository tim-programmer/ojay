// Runtime type info of overload sets (Type_Info_Overload_Set) and of
// polymorphic procedures (their type variables are
// Type_Info_Polymorphic_Variable), notes on enums, and the enums nested in
// the Type_Info structs as in Jai. The same at compile time.
// COMPILE_OUTPUT: compile time: 3 entries, returns T, notes [Palette, Exported]
#import "Basic";

f :: (x: int) -> int { return x; }
f :: (x: float) -> float { return x; }
f :: (s: string, n: $T) -> T { return n; }

g :: (x: $T, ys: [] T, p: *T) -> T { return x; }
h :: ($N: int, a: [N] $T, rest: ..$R) {}
apply :: (fn: (T) -> $R, x: $T) -> R { return fn(x); }

Color :: enum u8 @Palette @Exported { RED; GREEN; }
Plain :: enum_flags { A; }
With_Constant :: struct { N :: 3; x: int; }

describe :: (t: Type) {
    info := cast(*Type_Info) t;
    if info.type == {
      case .OVERLOAD_SET;
        s := cast(*Type_Info_Overload_Set) info;
        print("an overload set of %:\n", s.entries.count);
        for s.entries  print("  %\n", cast(Type) it);
      case .PROCEDURE;
        p := cast(*Type_Info_Procedure) info;
        print("a procedure %:", t);
        for p.argument_types {
            if it.type == .POLYMORPHIC_VARIABLE  print(" (var %)", (cast(*Type_Info_Polymorphic_Variable) it).name);
            else print(" %", cast(Type) it);
        }
        print("\n");
    }
}

main :: () {
    describe(type_of(f));
    describe(type_of(g));
    describe(type_of(h));
    describe(type_of(apply));
    print("same: %\n", type_of(g) == type_of(g));

    print("% %\n", type_info(Color).notes, type_info(Plain).notes.count);

    a := type_info([..] int);
    print("% %\n", a.array_type, a.array_type == .RESIZABLE);
    s := type_info(With_Constant);
    print("% %\n", s.members[0].name, s.members[0].flags == Type_Info_Struct_Member.Flags.CONSTANT);
    flags: Type_Info_Procedure.Flags = .IS_C_CALL | .HAS_VARARGS;
    print("%\n", flags);
    print("%\n", type_info(Plain).enum_type_flags == Type_Info_Enum.Enum_Type_Flags.FLAGS);

    #run {
        o := cast(*Type_Info_Overload_Set) type_of(f);
        v := cast(*Type_Info_Polymorphic_Variable) type_info(type_of(g)).return_types[0];
        print("compile time: % entries, returns %, notes %\n", o.entries.count, v.name, type_info(Color).notes);
    }
}
