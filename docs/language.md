# Language Support

What is not implemented yet is listed in [`TODO.md`](../TODO.md).

## Core Language

* **Declarations**: `x := 1;`, `x: int = 1;`, `x: int;` (zero/default init),
  `= ---` (uninitialized), constants `N :: 10;` (also struct and array literals
  of constants: `RED :: Color.{255, 0, 0};`, `T :: int.[1, 2];`), typed
  constants `N : s32 : 10;`, multiple declarations `a, b := 1, 2;` (`_` drops a
  value: `_, found := table_find(*t, key);`).
* **Types**: `s8..s64`, `u8..u64`, `int`, `float`/`float32`, `float64`, `bool`,
  `string`, `*T`, `[N]T`, `[]T`, `[..]T`, `Any`, `Type`, procedure types,
  `struct` (member defaults, anonymous `struct { }` / `union { }` members,
  `using` members, constants, `#place`, `#align`, `#this`), `union`, `enum` /
  `enum_flags` with explicit base types and values, type aliases, distinct types
  (`#type,distinct`, `#type,isa`) (see
  [Struct layout, constants and distinct types](#struct-layout-constants-and-distinct-types)).
* **Procedures**: Default and named arguments, multiple return values, variadic
  `..T` parameters (an array is passed to one as `f(..array)`, also to `print` /
  `sprint`: `print(format, ..args)`; parameters after the variadic one are
  passed by name, as in `join("a", "b", separator = ", ")`, and those without a
  default must be), procedure values, nested (non-capturing) procedures, short
  lambdas (see below), order-independent top-level declarations, `#foreign` /
  `#c_call` with `#system_library`, structs and unions by value across the C
  boundary, `#program_export` (see [C interop](c-interop.md)).
* **Short lambdas**: `(params) => expression` is a procedure whose body is
  `return expression;` (or just the expression when it has no value):
  `double :: (x: int) => x * 2;`, `apply((x) => x * x, 7)`. Parameters may leave
  out their types where the lambda is used as a procedure type (a typed
  variable, a parameter, `f: (int) -> int = (n) => n * 3;`), and take that
  type's parameter types, results, and `#c_call`. Without `-> T` (which may be
  written: `(x: int) -> float => ...`) and without such a type, the results are
  the expression's type. For a polymorphic parameter like `f: (T) -> $R`,
  untyped parameters get the types the other arguments bind
  (`map(xs, (x) => x * 2)`), and the lambda's result binds `$R`. Like nested
  procedures, lambdas do not capture locals. With one parameter the parentheses
  may be left out: `apply(x => x * 2, 3)`, `twice :: x => x * 2;`. The body may
  be a block, `(x) => { y := x + 1; return y * y; }`, which takes its parameter
  types and results from the procedure type it is used as (an argument, a typed
  variable); without one it has no results. A lambda bound with `::` whose
  parameters have no types is a polymorphic procedure, each untyped parameter
  with a type variable of its own (`add :: (a, b) => a + b;` is
  `(a: $a_Type, b: $b_Type)`): `add(1, 2)`, `add(1.5, 2.0)`.
* **Overloading**: Procedures with the same name in a scope form an overload set
  (also across imported modules; user procedures can overload built-ins such as
  `max`). The best fit wins: exact types, then constants that fit, then implicit
  conversions; an equally good overload declared nearer to the call wins over
  one from an import.
* **Polymorphic procedures**: `$T` in a parameter type introduces a type
  variable (later uses are plain `T`), inferred from the arguments through `$T`,
  `*$T`, `[]$T`, `[..]$T`, `[$N]$T`, procedure types (`f: (T) -> $R`), and
  polymorphic struct instances (`Vector($T, $N)`; a pattern with fewer arguments
  than the struct has parameters, `Table($K, $V)`, accepts any values for the
  others, and a bare `*Table` any instance; the return types can use the
  parameters' constants: `(t: *Table) -> t.Value_Type`). Untyped constants take
  their default type (`max_of(1, 2)` has `T = int`). Compile-time parameters are
  baked into the instance: `make :: ($T: Type) -> *T` is called as `make(int)`,
  and `$N: int` (or `$N := 10`) as `f(3, ...)`. In the body `T` is a type and a
  `Type` value (`size_of(T)`, `cast(T)`, `print("%", T)`). Each distinct set of
  bindings gets one instance. Polymorphic procedures take part in overloading
  (an equally good non-polymorphic overload wins) and work as operators and
  across modules; an instance is checked in the template's scope, and only when
  a call actually uses it.
* **Polymorphic procedures as values**: Where a procedure type is expected
  (`f: (int) -> int = square;`, an argument `apply(square, 9)` or
  `map(xs, square)`, an assignment, a cast), the instance of that type is used.
  Procedures with compile-time parameters must be baked first. A polymorphic
  literal works the same way: `f: (int) -> int = (x: $T) -> T { return x * 3; };`,
  `h: (s8) -> s8 = (x: $T) => x - 1;`.
* **Return-type inference**: A type variable introduced in the (first) return
  type, `convert :: (x: $T) -> $R`, takes the type the call's result is expected
  to have: `a: float = convert(7);`, an assignment, a typed parameter, a
  `return`, the other operand of an arithmetic operator. Without one it is an
  error.
* **Type constraints**: In `(e: *$T/Entity)` the type bound to `T` must be
  `Entity` or a struct with a `using` member that is (or `using`s) an `Entity`;
  `$T/Vec` with a polymorphic struct `Vec` accepts its instances;
  `$T/interface Has_Position` accepts any struct with all of `Has_Position`'s
  members (same names and types). A constraint that does not hold rules the
  procedure out of overloading.
* **Auto-baking**: A parameter `$$n: int` is baked into the instance (like `$n`)
  when the call passes a constant, and is an ordinary parameter otherwise, so
  `#if is_constant(n)` can choose code for each case. A default value is baked.
* **Baking**: `add_ten :: #bake_arguments add(b = 10);` is a copy of `add`
  without parameter `b`, which is the constant `10` in its body;
  `#bake_constants f(N = 3, T = float)` does the same for compile-time
  parameters (`$N`) and type variables (`$T`). Baking a `x: $T` parameter binds
  `T` to the value's type. If variables remain unbound the result is polymorphic
  (`show_any :: #bake_arguments show(label = "any");`). The values must be
  constants, the procedure must not be overloaded, and the result must be
  declared as a constant (`name :: #bake_...`).
* **Polymorphic structs**: `Vector :: struct ($T: Type, $N: int) { data: [N]T; }`
  (parameters can also be procedures:
  `Sorter :: struct ($T: Type, $less: (T, T) -> bool)`, used as
  `Sorter(int, ascending)` or with a literal; so can a procedure's compile-time
  parameters, `$f: (int) -> int`; `#if` of such a parameter is false when it is
  null), used as `Vector(float, 3)` in types and literals
  (`Vector(float, 3).{...}`), with default and named parameters
  (`Buffer(int, FILL = 7)`). Instances are cached by their parameter values, so
  `Vector(float32, 1 + 2)` is the same type, and are named like
  `Vector(float32, 3)` in diagnostics and `print`. The parameters of an instance
  are constants of its values too: `v.N`, `table.Key_Type`.
* **Operator overloading**: `operator + :: (a: V, b: V) -> V {...}` for binary
  operators, comparisons (`!=` falls back to `operator ==`), unary `-`, compound
  assignment (`operator +=`, else `a = a + b`), `#symmetric`, and indexing with
  `operator []`, `operator []=`, and `operator *[]`.
* **`using`**: Struct members (`using pos: Vec2;`, also pointers:
  `using transform: *Transform;` makes `e.x` mean `e.transform.x`), parameters
  (`(using e: *Entity)`), local declarations (`using e := ...;`), and
  `using x;` / `using Enum_Type;` statements, also at top level (for the whole
  program or module, exported to `#import` and `M :: #import` when under
  `#scope_export`, or private to the module/file under `#scope_module` /
  `#scope_file`).
* **`#as` struct members**: With `#as using base: Entity;` a `Player` converts
  implicitly to an `Entity` (its `base`), and a `*Player` to a `*Entity`
  (`*p.base`), also through several levels; `#as value: float;` makes a struct
  usable as a `float`.
* **Statements**: `if`/`else` (with or without `then`),
  `ifx c then x = 1 else x = 2;` (an `ifx` whose branches assign, or one branch,
  is an `if` statement), `if x == { case ...; }` switches (on integers, enums,
  bools, and strings) with `#through` and `#complete`, `while`, `for` over
  ranges, arrays, and values with a `for_expansion` (`it`, `it_index`, named
  iterators, `for *`, `for <`, `remove it`), labeled `break`/`continue`,
  `defer`, `return`, compound assignment, parallel assignment.
* **Expressions**: Arithmetic, bitwise, and shift operators, rotates `<<<` and
  `>>>` (and `<<<=` / `>>>=`: by the amount modulo the operand's width; the bits
  of signed integers rotate too), pointer arithmetic, `.*` / `<<` dereference,
  `cast(T)`, `cast,trunc(T)`, `xx`, `ifx`, struct literals `T.{...}` / `.{...}`,
  array literals `T.[...]` / `.[...]`, inferred enum members `.NAME`, `size_of`,
  `type_of`, `#char`, `#string`, `#file`, `#filepath` (the directory of the
  file, ending in `/`), `#line`, `#if`, `#compile_time` (true in code that runs
  at compile time, false in the program; not a constant, so `if #compile_time`,
  not `#if`), `#assert` (`#assert cond, "message";`), `#load`, `#location(x)`
  and `#caller_location` (see [Metaprogramming](metaprogramming.md)),
  `#procedure_of_call(f(x))` (the procedure a call would call; see
  [Metaprogramming](metaprogramming.md)), `#procedure_name()` (the enclosing
  procedure's name; in a polymorphic instance the template's), `#exists(name)` /
  `#exists(Module.name)` (whether the name is visible there, a constant `bool`
  for `#if`), `is_constant(x)` (whether `x` is a compile-time constant; `x` is
  not evaluated; in an `#expand` macro also true for a parameter given a
  constant), `initializer_of(T)` (a procedure `(*T) -> ()` that sets a `T` to
  its default value, or null when that is all zeros).
* **Literals**: Integers (`1_000`, `0xFF_FF`, `0b1010`), floats (`1.5`,
  `2.0e3`), and float bit patterns `0h3F80_0000`: 8 hex digits are a `float32`,
  16 a `float64`, 4 a float16's bits (as a `float32`: `0h3c00` is `1.0`).
* **Procedure directives**: `#deprecated` / `#deprecated "note"` (each call gets
  a compiler warning), `-> T #must` (dropping the result of a call is an error),
  `#no_abc` (no array bounds checks in the procedure's body), `#entry_point`
  (without a body, `start :: () #entry_point;` is a procedure that calls `main`;
  with one, only a flag), `#no_call` (only a flag:
  `Code_Procedure_Header.Flags.NO_CALL`), and `inline`:
  `f :: inline (x: int) {...}` inlines every call of `f`, `inline f(x)` that one
  call (also at `-O0`).
* **Modules**: `#import "Name"` finds `Name.jai` or `Name/module.jai` in a
  `modules` directory next to the importing file, in a `-I` directory, among the
  compiler's built-in/embedded modules, or in the shipped on-disk module
  directories (`$OJAY_MODULES_DIR` and `<prefix>/lib/ojay/modules`, searched
  automatically by all `ojay-*` compilers and `ojay-lsp`). Each module has its
  own scope: its declarations are visible where it is imported, imports are not
  transitive, and a program's own declarations take precedence.
  `M :: #import "Name";` makes them available only as `M.name` (procedures,
  types, constants), for built-in modules too. Each file starts in
  `#scope_export`; declarations after `#scope_module` are visible only in the
  module's own files (in the main program that changes nothing), and after
  `#scope_file` only in their own file, so two files (of a module or the
  program, `#load`ed or not) can each have a private declaration of the same
  name. The directive in effect also applies inside top-level `#if` and to what
  a top-level `#insert` declares. A `#load` inside a top-level `#if`
  (`#if CPU == .ARM32  #load "board.jai";`) declares the file's contents only
  when its branch is taken; each branch may load the same file.
* **Module parameters**: A module that starts with
  `#module_parameters (LOUD := false, COUNT: s64 = 1) (TRACE := false);` has
  them as constants (`COUNT : s64 : 1`, `LOUD :: false`), which an import sets:
  `G :: #import "Greeter"(LOUD = true, COUNT = 2);`. Each set of parameter
  values makes an instance of the module of its own: its own declarations, types
  (`G.Shape` is not `H.Shape`; a type mismatch between them names where each
  comes from), globals, and top-level `#run`s. Imports whose parameters have the
  same values share one, however they are written: `(N = 2)`, `(N = 1 + 1)`, and
  `(N = TWO)`, or no arguments and the defaults written out. The arguments are
  constants checked in the importing module. A block after the lists declares
  names of the module that the defaults may use:
  `#module_parameters (N := DEFAULT_N) { DEFAULT_N :: 3; }` (they are the
  module's declarations, visible in it and to importers). The second list holds
  program parameters: one setting for the whole program, which every instance
  sees, given in a second argument list (`#import "Greeter"()(TRACE = true)`)
  and only by the main program; setting them differently twice is an error.
  Unknown names, a parameter without a default that the import does not give,
  and arguments for a module without `#module_parameters` (or a built-in one)
  are errors.
* **Runtime checks**: Array bounds checks; `assert(cond)`,
  `assert(cond, "message")`, `assert(cond, "x is %", x)` (formatted like
  `tprint`, only when the assertion fails), and `loc = ...` to report another
  location than the call
  (`check :: (x: int, loc := #caller_location) { assert(x > 0, loc = loc); }`).

See also:
* [Modules](modules.md) and [Linux Graphics & Multimedia Modules](graphics.md)
* [C Interop & ABI](c-interop.md)
* [Context & Allocators](context-and-allocators.md)
* [Runtime Type Information](rtti.md)
* [Compile-Time Execution & Metaprogramming](metaprogramming.md)

## Struct Layout, Constants and Distinct Types

```jai
S :: struct {
    N :: 3;                  // a constant: S.N, also s.N
    data: [N] int;
    T :: float32;            // a type constant: x: S.T;
    make :: () -> S { ... }  // a procedure constant: S.make()
    next: *#this;            // #this: the struct (in a polymorphic struct, the instance)
}
Overlay :: struct { a: s64; #place a; b: float64; }   // b overlaps a
Aligned :: struct { tag: u8; v: [4] float32 #align 16; }   // v at offset 16
Handle  :: #type,distinct u32;                          // a type of its own
```

* **Constants**: `name :: value;` (and `name : T : value;`) in a struct body.
  They take no space. Inside the body (member types, defaults, the procedures
  declared there) they are visible by name, outside as `S.N`, `value.N`, or
  `pointer.N` (a member of the same name wins; the value before the `.` is not
  evaluated). A constant can be a number, string, bool, type, procedure
  (overloads, polymorphic procedures, and `#expand` macros included), struct, or
  enum. In a polymorphic struct each instance has its own
  (`Buf :: struct ($N: int) { SIZE :: N * 2; }`, `Buf(4).SIZE`). Constants made
  by an `#insert` in the body work the same way. They are resolved once the
  struct is laid out, so `N :: size_of(S);` works; a member type that needs such
  a constant is circular. Assigning to one is an error.
* **`#place` and `void` members**: `#place m;` before members makes the next
  member start at earlier member `m`'s offset (aligned up to its own alignment);
  the ones after it follow on from there, as Jai's pre-union idiom. The struct's
  size and alignment cover every member. Rules for initialization: two members
  that overlap may not both have a default value (their own or their type's); a
  struct literal may not set two members that overlap; and a member set in a
  literal replaces the defaults of the members it overlaps (they are not written
  at all, so the bytes outside the set member are zero). `print` shows every
  member, each read from its own offset. `#place` is not allowed in a union.
  A member of type `void` takes no space: it marks an offset for `#place`
  (`start: void; lo, hi: u16; #place start; whole: u32;`). It cannot have a
  value or be set in a literal (positional values skip it), `*s.start` is its
  address (a `*void`), `print` leaves it out, and `Type_Info` lists it with type
  `void`. Unions cannot have `void` members.
* **`#align N`**: `x: T #align N;` (after the type, or after `= value`): the
  member's offset is a multiple of `N`, a power-of-two constant, and the
  struct's alignment is at least `N`; it sets
  `Type_Info_Struct.Textual_Flags.ALIGNED`. Locals, globals, temporaries, and
  struct members of such a type get that alignment. `New` and `NewArray` of a
  type aligned more than the heap guarantees (8 bytes on 32-bit targets, 16 on
  x86-64) ask the runtime's heap for an aligned block, which `free` takes as
  usual; so do dynamic arrays of such a type (`array_add`, `array_reserve`),
  which move to a new aligned block when they grow instead of resizing in place.
  Other allocators are asked with the mode `ALLOCATE_ALIGNED` (an ojay
  extension: `size` bytes aligned to `old_size`), which `temporary_allocator`
  handles too; one that returns null for it (as Jai allocators do for modes they
  do not know) is asked with `ALLOCATE`, and a block that is then not aligned
  stops the program with a message.
  `#align N` also works on variables, local or global
  (`buffer: [64] u8 #align 32;`, `x := 0 #align 16;`), also in `#run` code; not
  on constants or parameters. `#align` on a struct (`} #align 64`) is rejected:
  in Jai it has no effect there.
* **`#no_padding`**: `S :: struct #no_padding { a: u8; b: u32; }`: the members
  follow each other without gaps and the struct's alignment is 1 (here
  `size_of(S)` is 5), as in a C packed struct; a member's own `#align` still
  counts. It sets `Textual_Flags.NO_PADDING`. Loads, stores, and copies of its
  members through the struct are marked unaligned (LLVM splits them on targets
  that need aligned accesses), and such a member passed as an `Any`
  (`print("%", s.b)`) is copied first; a pointer taken to a member (`*s.b`) is
  an ordinary pointer and may be misaligned, as in C. A `#no_padding` struct is
  not passed by value to C.
* **`#this`**: In a struct body, `#this` is the struct (`next: *#this;`, the
  instance in a polymorphic struct); in a procedure body it is the procedure
  itself (`return n * #this(n - 1);`). Elsewhere, and in `#expand` macro bodies,
  it is an error.
* **Layout consistency**: The layout is computed once (the type table), and
  codegen, the `#run` interpreter, `size_of`, `Type_Info`, and the C ABI all use
  it, so it is the same on every target and at compile time. In LLVM, a struct
  with `#align` padding has explicit padding elements, and members that overlap
  an earlier one are reached by byte offset.
* **`#type,distinct`**: `Name :: #type,distinct T;` makes a type with `T`'s
  layout (and kind) that is not `T`: there is no implicit conversion between
  them, in either direction, nor to other types (also not `Handle` to `u64`).
  `cast` and `xx` convert either way (also between a distinct struct or array
  and its base). The operators of `T` work on two values of the distinct type,
  and an untyped constant converts to it (`h: Handle = 5;`, `h + 1` is a
  `Handle`), as for `T` itself; mixing it with a `T` (`h + u`) is a type
  mismatch. Overload resolution, polymorphic inference (`$T` binds to `Handle`),
  and `operator` overloads see it as a type of its own. It works for numbers,
  floats, strings, pointers, arrays, enums (their values), and structs (members,
  defaults, literals `Point.{1, 2}`, `S.N` constants), and across the C ABI it
  is its base type. `Alias :: Handle;` is an alias of it, not another distinct
  type. A distinct type must be declared as a named constant.
  `type_info(Handle)` is a `*Type_Info_Variant` (see
  [Runtime type information](rtti.md)), and diagnostics, `type_of`, and `print`
  use its name.
* **`#type,isa`**: `Name :: #type,isa T;` is a distinct type that also converts
  implicitly to `T` (and from there as `T` does: an `isa u8` becomes an `s64`
  argument), but not back, nor to other distinct types. In overloading,
  converting to its own base is preferred to every other conversion, so `f(u32)`
  beats `f(s64)` for an `isa u32`, and an `isa` of an `isa` picks the nearer
  base. Mixed with its base in an operator (`i + u`), the result has the base
  type. Its `Type_Info_Variant` has `variant_flags` `.ISA`.
* **Differences from Jai**: Struct constants' `offset_in_bytes` is 0; an untyped
  constant converts to a distinct numeric type implicitly; `#type,isa` follows
  the description above (Jai's exact rules for distinct and `isa` types are not
  documented publicly); `Type_Info_Variant` has only `name`, `variant_of`, and
  `variant_flags`.

## Inline Assembly

```jai
SHIFT :: 2;
#if CPU == .ARM32 {
    enable_interrupts :: () { #asm { cpsie i } }
    add_and_shift :: (x: s32, y: s32) -> s32 {
        #asm {
            add x, x, y      // x and y are the variables: registers chosen by the compiler
            lsl x, x, #SHIFT // a named integer constant becomes its value
        }
        return x;
    }
}
```

* `#asm { ... }` in a procedure body holds the target's own instructions (Intel
  syntax on x86-64, as in Jai; ARM unified syntax on Cortex-M; the RISC-V syntax
  on the ESP32-C6), separated by `;` or newlines, with `//` and `/* */`
  comments. Text before the `{` (Jai's CPU feature list) is ignored.
* An identifier that names a variable (a local, parameter, or global of an
  integer, enum, float, or pointer type) is an operand: the compiler puts it in
  a register (a general one; on x86-64 an SSE register for floats, on ARM a VFP
  one), reads it before the block, and writes it back after. A named integer
  constant becomes its value. Other names (registers such as `rsp`, special
  registers such as `PRIMASK`, CSRs such as `mstatus`, mnemonic suffixes such as
  `.f32`) stay as written, so a variable named like a register hides it. Labels
  defined in the block (`again:`) are made unique to each copy of it (inlining,
  macros); use them rather than numeric labels. A line in quotes (`"wfi"`) is
  passed on unchanged.
* **Registers**: As in Jai, `name: gpr;` declares a general register and
  `name: vec;` a float / vector one (SSE on x86-64, VFP on ARM), chosen by the
  compiler, for the block's own use (no value before or after it).
  `name: gpr === reg;` declares it in a given register, and `x === reg;` puts a
  variable operand in one, for instructions with fixed registers (x86 `div`,
  `cpuid`, shifts by `cl`; calls on ARM / RISC-V). On x86-64 `reg` may be Jai's
  short `a`, `b`, `c`, `d` or any width's name (`rax`, `eax`, `r8`, `xmm1`); on
  ARM `r0`..`r12`, `lr`, `s0`..`s31`; on RISC-V the ABI names (`a0`, `t1`, ...)
  or `x5`..`x31`. The stack and frame pointers cannot be pinned.
* **Inline register declarations**: A register can also be declared where it is
  first used, as in Jai: `mov t:, x` declares `t` a general register, and
  `movss v: vec, x`, `udiv q: gpr === r3, a, b` give the kind and a fixed
  register. Later instructions of the block use it by name. (A name followed by
  a colon counts as a declaration only before a `,`, the end of the instruction,
  `gpr` / `vec`, or `===`, so `fs:[...]`, `fs:0x28`, and `#:lower16:` stay as
  written.)
* **`#bytes`**: `#bytes 0x0f, 0x0b` puts the bytes themselves into the code (an
  assembler `.byte` directive), for instructions the assembler does not know;
  the bytes are integers or named integer constants.
* **Volatility and clobbers**: Every block is volatile and clobbers memory (and
  the flags), so the compiler neither removes nor moves it, and memory is reread
  after it. The registers named in the block (other than its operands; not the
  stack or frame pointer) are clobbered: the compiler keeps nothing there across
  the block (an ojay rule: Jai's assembler knows each instruction's registers,
  ojay passes the text on). An instruction that changes a register it does not
  name (x86 `cpuid`, `div`) needs that register declared, pinned
  (`b: gpr === b;`), which also makes it clobbered. Assembler errors are
  reported at the block. `#asm` cannot run in `#run` code.
* **Target constants**: `CPU` (`CPU_Tag`: `.X64`, `.ARM32`, `.RISCV32`,
  `.ARM64`) and `OS` (`Operating_System_Tag`: `.LINUX`, `.NONE` on bare metal,
  `.FREERTOS` and `.ZEPHYR` under those RTOSes (`--os`), ...) are constants for
  the target, for `#if`.
