# Runtime Type Information (RTTI)

```jai
describe :: (value: Any) {
    info := value.type;                       // a Type is a pointer to its Type_Info
    if info.type == .STRUCT {
        s := cast(*Type_Info_Struct) info;
        for s.members  print("% : % at %\n", it.name, cast(Type) it.type, it.offset_in_bytes);
    }
}
e := type_info(Color);                        // *Type_Info_Enum
for e.names  print("% = %\n", it, e.values[it_index]);
```

## Overview

* Every type has a `Type_Info` in the compiled program (emitted only for the
  types a program uses as values: `Any`, `type_of`, `type_info`, `Type`
  constants).
* A `Type` value points to its `Type_Info`: `Type` converts implicitly to
  `*Type_Info`, a `*Type_Info_*` converts to `*Type_Info` and to `Type`, and
  `cast(*Type_Info_Struct) T` / `cast(Type) info` convert explicitly. Members of
  a `Type` value are those of its `Type_Info` (`value.type.runtime_size`).
* `type_info(T)` returns the struct for `T`'s kind: `*Type_Info_Integer`,
  `_Float`, `_Pointer`, `_Array`, `_Struct`, `_Enum`, `_Procedure`, `_Variant`
  (distinct types), `_Overload_Set`, `_Polymorphic_Variable`, or `*Type_Info`
  for the others.
* `print` reads the same tables, so they are one copy per type in read-only
  data. The declarations live in `src/core.jai`; as in Jai, the enums of the
  members are declared inside the structs.

## `Type_Info` Structs

`Type_Info` has `type` (a `Type_Info_Tag`: `INTEGER`, `FLOAT`, `BOOL`, `STRING`,
`POINTER`, `PROCEDURE`, `VOID`, `STRUCT`, `ARRAY`, `OVERLOAD_SET`, `ANY`,
`ENUM`, `POLYMORPHIC_VARIABLE`, `TYPE`, `CODE`, `VARIANT`) and `runtime_size`.

Each specialized struct starts with `using info: Type_Info` and adds:

* **Integers (`Type_Info_Integer`)**: `signed`.
* **Pointers (`Type_Info_Pointer`)**: `pointer_to`.
* **Arrays (`Type_Info_Array`)**: `element_type`, `array_type` (an enum of its
  own: `FIXED`, `VIEW`, `RESIZABLE`), and `array_count` (`-1` unless fixed).
* **Structs and unions (`Type_Info_Struct`)**:
  * `name`, `members` (`Type_Info_Struct_Member`: `name`, `type`,
    `offset_in_bytes`, `flags` (`Type_Info_Struct_Member.Flags`), `notes`),
    `textual_flags` (`Type_Info_Struct.Textual_Flags`: `.UNION`, `.ALIGNED` when
    a member has `#align`, `.NO_PADDING` when `#no_padding`), `initializer` (a
    procedure that sets a value to the struct's defaults, null when those are
    all zeros), and `notes`.
  * Notes are written `x: int @Min1 @Max10;` (members) and
    `S :: struct @Serializable { ... }` (structs), and listed without the `@`.
  * `members` includes the struct's constants in declaration order, with flag
    `CONSTANT`, offset `0`, and the constant's type (`Type` for a type constant,
    the procedure type for a procedure; untyped numbers as `s64` / `float32`;
    polymorphic procedures and structs are not listed). Members that overlap
    (`#place`) have the same offsets.
  * For an instance of a polymorphic struct:
    * `polymorph_source_struct`: a `Type_Info_Struct` for the polymorphic struct
      itself, the same for all its instances (its name, notes, and members). A
      member type that uses the parameters is described as `type_of` describes a
      polymorphic procedure, so `next: *T` is `*$T` with `T` a
      `Type_Info_Polymorphic_Variable`; `[4] T`, `[] T`, and `(T, int) -> *T`
      are built around it; and other patterns (`[N] T` with a value parameter
      `N`, `Box(T)`) are one variable named as written. Members without a
      written type (`x := N;`), and those that do not use the parameters, have
      the instance's types; offsets are `-1`, as they depend on the parameters.
      The struct's constants are listed as in an instance (flag `CONSTANT`),
      with typed constants (`EMPTY : T : 0;`) and procedures
      (`make :: (x: T) -> Ring(T, N)`, from their parameter and return types)
      described the same way, untyped ones with the instance's type and type
      constants as `Type`; a constant that uses the parameters
      (`SIZE :: N * 2;`) counts as one, so `items: [SIZE] T` is the variable
      `[SIZE]T`.
    * `specified_parameters` (members: each parameter's name, type — `Type` for
      a type parameter — and its value's offset in `constant_storage`) and
      `constant_storage` (the values).
* **Enums (`Type_Info_Enum`)**: `name`, `internal_type`, `enum_type_flags`
  (`Type_Info_Enum.Enum_Type_Flags`: `.FLAGS`), `names`, `values`, `notes`
  (`E :: enum u8 @Palette { ... }`), and `member_notes` (an ojay addition: each
  member's notes, `RED @Primary;` or `GREEN :: 5 @Primary;`, as a `[] string`
  per member parallel to `names`; an empty array when no member has notes).
* **Procedures (`Type_Info_Procedure`)**: `argument_types`, `return_types`, and
  `procedure_flags` (`Type_Info_Procedure.Flags`: `IS_C_CALL`, `HAS_VARARGS`).
* **Distinct types (`Type_Info_Variant`)**: `name`, `variant_of` (the base
  type's `Type_Info`), and `variant_flags` (`Type_Info_Variant.Flags`: `.ISA`
  for `#type,isa`), with tag `VARIANT` and the base's `runtime_size`. Generic
  code follows `variant_of` to reach the base's kind; `print` does, and prints
  the name as the type.

## Overload Sets and Polymorphic Procedures

`type_of(f)` where `f` names several procedures is an overload set
(`Type_Info_Overload_Set`: `entries`, the procedures' types in declaration
order, polymorphic ones included).

For a polymorphic procedure it is the procedure's type, with its type variables
as `Type_Info_Polymorphic_Variable` (`name`): `g :: (x: $T, ys: [] T) -> T` has
type `($T, []$T) -> $T`. A pattern not made of the variables with pointers,
arrays, and procedure types (`Table($K, $V)`, `[N] $T` with a compile-time `$N`)
is one variable, named as written. These types only describe: no variable or
parameter can have one, and their `runtime_size` is 0. (A call or an assignment
to a procedure type still picks one procedure as usual.)

## Compile-Time (`#run`) Behaviour

Under `#run` the same structs are laid out in compile-time memory when first
accessed, for the target's pointer size. A `#run` result that points to a
`Type_Info` (`info :: #run type_info(T);`) becomes a pointer to the compiled
program's `Type_Info` of that type. Reading past the end of the actual
`Type_Info_*` struct (a `Type_Info` cast to the wrong kind) is an error.

## Differences from Jai

* A distinct type is a `Type_Info_Variant` with `name` and `variant_of` (as Jai
  code uses them) and ojay's own `variant_flags`: Jai's full declaration is not
  public, so any further members it has are not reproduced.
* `ANONYMOUS` (`0x100`) marks anonymous struct and union members.
* `Any.type` has type `Type`, which converts to `*Type_Info` as needed.
