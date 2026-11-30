// ojay's core declarations: the parts of Jai's Preload that every module
// sees and that need no context (the context and allocators are in
// preload.jai). Using them costs nothing until a program does.

// ------------------------------------------------------------------ for_expansion

// The flags a `for` over a value passes to its for_expansion macro (a
// compile-time constant there): `for *` sets POINTER, `for <` REVERSE.
For_Flags :: enum_flags u32 {
    POINTER :: 0x1;
    REVERSE :: 0x2;
}

// ------------------------------------------------------------------ the target
//
// CPU and OS (constants of these types) say what the program is compiled for:
// `#if CPU == .X64 { ... }`. ARM32 (Cortex-M), RISCV32, OS NONE (bare
// metal) and the RTOSes (bare metal under FreeRTOS or Zephyr: ojay-arm32
// --os freertos|zephyr) are ojay's.

CPU_Tag :: enum u32 {
    X64;
    ARM64;
    ARM32;
    RISCV32;
}

Operating_System_Tag :: enum u32 {
    WINDOWS;
    LINUX;
    MACOS;
    ANDROID;
    IOS;
    NONE;      // bare metal
    FREERTOS;  // bare metal under FreeRTOS
    ZEPHYR;    // bare metal under Zephyr
}

// ------------------------------------------------------------------ runtime type information
//
// A `Type` value points to its Type_Info, and type_info(T) returns it as the
// Type_Info_* struct for T's kind. The compiler emits these tables (codegen
// and the #run interpreter fill them in by member name), and the runtime's
// print reads them (runtime/ojay_runtime.c mirrors the layout), so the three
// must agree.
//
// As in Jai, the enums of the members are declared inside the structs
// (Type_Info_Struct_Member.Flags, Type_Info_Procedure.Flags, ...), and
// Type_Info_Array.array_type has an enum type of its own. Some members are in
// another order than in Jai.

Type_Info_Tag :: enum u32 {
    INTEGER              :: 0;
    FLOAT                :: 1;
    BOOL                 :: 2;
    STRING               :: 3;
    POINTER              :: 4;
    PROCEDURE            :: 5;
    VOID                 :: 6;
    STRUCT               :: 7;
    ARRAY                :: 8;
    OVERLOAD_SET         :: 9;
    ANY                  :: 10;
    ENUM                 :: 11;
    POLYMORPHIC_VARIABLE :: 12;
    TYPE                 :: 13;
    CODE                 :: 14;
    VARIANT              :: 15;  // a distinct type (Type_Info_Variant)
}

Type_Info :: struct {
    type: Type_Info_Tag;
    runtime_size: s64;
}

Type_Info_Integer :: struct {
    using info: Type_Info;
    signed: bool;
}

Type_Info_Float :: struct {
    using info: Type_Info;
}

Type_Info_Pointer :: struct {
    using info: Type_Info;
    pointer_to: *Type_Info;
}

Type_Info_Array :: struct {
    using info: Type_Info;
    element_type: *Type_Info;
    array_type: enum u32 {
        FIXED     :: 0;
        VIEW      :: 1;
        RESIZABLE :: 2;
    };
    array_count: s64;  // FIXED: the count; -1 otherwise
}

Type_Info_Struct_Member :: struct {
    name: string;
    type: *Type_Info;
    offset_in_bytes: s64;
    flags: Flags;
    notes: [] string;  // `name: T @note;`: the notes, without '@'

    Flags :: enum_flags u32 {
        CONSTANT        :: 0x1;   // a constant (`N :: 3;`): no storage, offset_in_bytes is 0
        IMPORTED        :: 0x2;
        USING           :: 0x4;   // `using name: T;`
        PROCEDURE_VALUE :: 0x8;
        ANONYMOUS       :: 0x100; // ojay: an anonymous struct or union member (its name is empty)
    }
}

Type_Info_Struct :: struct {
    using info: Type_Info;
    name: string;
    members: [] Type_Info_Struct_Member;
    textual_flags: Textual_Flags;
    initializer: (*void) -> ();  // sets a value to the struct's default value; null when that is all zeros
    notes: [] string;            // `S :: struct @note { ... }`

    // An instance of a polymorphic struct (`Pair(int, 3)`): the polymorphic
    // struct itself (a Type_Info_Struct with its name and no members), and
    // the parameters it was given. Each parameter's value is in
    // constant_storage at its offset_in_bytes (a type parameter's is a Type).
    // Null and empty for other structs.
    polymorph_source_struct: *Type_Info_Struct;
    specified_parameters: [] Type_Info_Struct_Member;
    constant_storage: [] u8;

    Textual_Flags :: enum_flags u32 {
        FOREIGN    :: 0x1;
        UNION      :: 0x2;
        NO_PADDING :: 0x4;
        TYPE_TAG   :: 0x8;
        ALIGNED    :: 0x10;  // some member has #align
    }
}

Type_Info_Enum :: struct {
    using info: Type_Info;
    name: string;
    internal_type: *Type_Info_Integer;
    enum_type_flags: Enum_Type_Flags;
    names: [] string;
    values: [] s64;
    notes: [] string;  // `E :: enum @note { ... }`
    member_notes: [] [] string;  // ojay: each member's notes (`RED @Primary;`), parallel to names; empty without any

    Enum_Type_Flags :: enum_flags u32 {
        FLAGS     :: 0x1;  // enum_flags
        SPECIFIED :: 0x2;  // #specified (not supported yet: never set)
    }
}

Type_Info_Procedure :: struct {
    using info: Type_Info;
    argument_types: [] *Type_Info;
    return_types: [] *Type_Info;
    procedure_flags: Flags;

    Flags :: enum_flags u32 {
        IS_C_CALL   :: 0x1;
        HAS_VARARGS :: 0x2;  // the last argument type is the view the variadic arguments arrive in
    }
}

// A distinct type (`Handle :: #type,distinct u32;`, or `#type,isa`): its name
// and the Type_Info of the type it was made from. runtime_size is the base's size.
Type_Info_Variant :: struct {
    using info: Type_Info;
    name: string;
    variant_of: *Type_Info;
    variant_flags: Flags;

    Flags :: enum_flags u32 {
        ISA :: 0x1;  // #type,isa: converts implicitly to variant_of
    }
}

// The type of an overloaded procedure's name (`type_of(f)` when there are
// several `f`): the types of its procedures, in declaration order.
Type_Info_Overload_Set :: struct {
    using info: Type_Info;
    entries: [] *Type_Info_Procedure;
}

// A type variable of a polymorphic procedure (`$T`): in the type of the
// procedure (`type_of(f)` for `f :: (x: $T) -> T`), where its argument and
// return types use it. `name` is the variable's name, or the pattern it is
// part of when the pattern is not a pointer to or array of it (`Table($K, $V)`).
Type_Info_Polymorphic_Variable :: struct {
    using info: Type_Info;
    name: string;
}

// ------------------------------------------------------------------ source locations

// What #location(x) and #caller_location give. Files have an absolute path;
// code in the embedded modules reports their names (<Basic>, <Math>, ...),
// and text made by #insert reports where it was inserted.
Source_Code_Location :: struct {
    fully_pathed_filename: string;
    line_number: s64;
    character_number: s64;
}
