# Compile-Time Execution and Metaprogramming

## Compile-Time Execution (`#run`)

`#run` executes code while compiling:

```jai
make_crc_table :: () -> [256]u32 { ... }
CRC_TABLE :: #run make_crc_table();     // a constant [256]u32
buffer: [#run compute_size()]u8;        // anywhere a constant is needed
#run print("built at compile time\n");  // a statement: run for its side effects
```

* **`#run` expressions**: `#run expr` is a constant of the expression's type. It
  works anywhere a constant does: constant declarations, array sizes, `#if`,
  `#assert`, `$N` arguments, struct member defaults, global initializers.
  Results can be integers, floats, bools, strings, enums, `Type`s, fixed arrays,
  and structs (nested, including polymorphic struct instances). Indexing a
  constant array with a runtime index reads a read-only table in the object
  file.
* **Baking memory into the program**: Results can also contain memory: array
  views, dynamic arrays, pointers, `Any`s, and procedure values (also a whole
  `Context`). The memory they point to is baked into the program as writable
  globals (one per object, so two pointers into it stay consistent, and pointers
  may form cycles, as in a ring of nodes): the items of a view or dynamic array,
  the heap block a pointer points into (the whole allocation, so pointer
  arithmetic within it works) or else the one value, and the value of an `Any`.
  A baked dynamic array owns no memory (`allocated` is 0): `array_add` copies
  the items into new memory, and `array_free` / `array_reset` leave them alone.
  A union is baked as its first member that covers all of it. A `*void` must
  point into memory the `#run` code allocated: it shares the object when the
  result also reaches that heap block through a typed pointer, else the block is
  baked as bytes (and pointers stored in it are not followed).
* **`#run` statements**: `#run expr;` as a statement (at top level or in a
  procedure body) runs during compilation and produces no code. Top-level ones
  run in source order after the program's declarations are resolved.
  `#run { statements }` is short for `#run () { statements }();`.
* **`#compiler` procedures**: `build :: () #compiler { ... }` only runs at
  compile time: in `#run`, `#insert`, and `#modify` code and in other
  `#compiler` procedures. Program code that uses one is an error at the use.
  ojay compiles every global procedure it resolves, so a procedure that calls a
  `#compiler` procedure must be `#compiler` itself (as Jai code usually is). The
  procedures of modules `Compiler` and `Program_Print` are all `#compiler`.
* **What `#run` can execute**: Locals, all statements (`if`, `while`, `for`,
  switches, `defer`, `break`/`continue`), calls (recursion, overloads,
  polymorphic procedures, operators, procedure values), pointers into its own
  memory, fixed arrays, views, dynamic arrays (`array_add`), strings, `New`,
  `alloc`/`free`, and the `Basic` and `Math` built-ins. `print` writes to the
  compiler's standard output. The context works as at run time: `#run` code
  starts with the default context, can `push_context`, and can use allocators
  written in Jai, including ones that hand out memory from a buffer of the
  `#run` code (every access is still checked).
* **Globals and `#no_reset`**: Global variables start with their initial values
  in each `#run`; writes to them stay local to that evaluation and do not change
  the compiled program. Except `#no_reset` ones (`table: [256] u8 #no_reset;`,
  after the type or the value): what a `#run` leaves in them becomes their
  initial value, for the next `#run` and in the compiled program, made constant
  like a `#run` result (memory they point to, such as a dynamic array's items,
  is copied into the object file; such an array copies its items when it grows).
* **Target layout & lazy checking**: Values are laid out as on the target
  (sizes, alignment, struct offsets, 4-byte pointers on ARM and RISC-V), so
  `size_of`, pointer arithmetic, and casts agree with the compiled program when
  cross-compiling. Procedures are checked when `#run` first calls them.
  Polymorphic instances that only `#run` needs are not compiled into the object
  file.
* **Errors and limits**: Calling a `#foreign` procedure, `volatile_load` /
  `volatile_store`, dereferencing a fixed address (memory-mapped registers do
  not exist at compile time), a result with a `*void` that points outside the
  `#run` code's heap, and run-time errors (division by zero, out-of-range shifts
  and float-to-int conversions, failed bounds checks, failed `assert`, `exit`,
  invalid memory accesses) report the `#run` site and the call stack of the
  evaluation. Limits: 50 million steps (statements, loop iterations, and calls;
  an infinite loop is reported after a few seconds), 20,000 nested calls, 256 MB
  of heap, and 16 MB of locals.

### `#run,host`

`#run,host expr` (also `#run,host { ... }` and as a statement, at top level or
in a procedure body) runs with the host's settings instead of the target's:
`CPU`, `OS`, and the layout of the machine the compiler runs on
(`size_of(*void)` is 8 on x86-64 while the target is the 32-bit Cortex-M33 or
RISC-V):

```jai
HOST_POINTER :: #run,host size_of(*void);  // 8 on an x86-64 host, for any target
#run,host print("compiled on %\n", OS);
```

* The code is checked a second time, in a separate check of the program: the
  same source files, parsed again, with the host's `CPU` / `OS` and a type table
  laid out for the host's pointer size. Top-level `#if` is decided for the host
  there, so code the host reaches may be different code (`#if CPU == .X64 { ... }`).
  Only what the `#run,host` code reaches is checked (and run) there; the
  program's other top-level `#run` and `#assert` do not run again. The host's
  check is made at the first `#run,host` and reused (made again when the program
  has gained files, from `add_build_file` / `add_build_string`).
* The code sees the declarations of its file and module and what they import,
  not the names local to a procedure or struct around it: a local name that the
  host's check would resolve to another (global) declaration is an error, and
  one with no global of that name is undeclared there.
* The result comes back by value when the program has the same type: integers,
  floats, bools, strings, enums (by value: the program's enum declared at the
  same place, e.g. `CPU_Tag`), distinct types of these, and fixed arrays and
  structs of them (each member the same name and type on both sides: a member
  whose type `#if` decides differently is an error). Pointers, array views,
  dynamic arrays, `Any`, procedures, `Type`s, `Code`, unions, `#place` structs,
  polymorphic struct instances, and types the program does not have (declared in
  a procedure or only for the host) are errors at the `#run,host`. The result is
  a constant like any `#run` result (array sizes, `#if`, typed by a
  declaration's type).
* Where host and target are the same (`CPU`, `OS`, and pointer size, e.g.
  `ojay-x86_64` compiling for x86-64 Linux), `#run,host` is exactly `#run` (its
  results can then also be pointers and other memory).
* `#run,host,stallable` is an error: a message loop reads the messages of the
  target's compilation, so it runs with the target's settings. The modifiers can
  be given in either order (`#run,stallable` must be at top level). `#run,host`
  code cannot add code to the program (`add_build_string` / `add_build_file`) or
  use other workspaces (`compiler_create_workspace`, build options).
* Errors in the host's check or run name the `#run,host` they come from (with
  the host's settings).

**Differences from Jai (`#run`)**: `sin`, `pow`, and other transcendental
functions use the host's math library, whose last-bit rounding can differ from
the target's `libm`. Jai's exact rules for `#run,host` are not public; the
choices above (a second check that sees only declarations outside procedures,
results by value, no `,stallable`) are ojay's. The compiler's host is detected
when ojay is built (x86-64 / AArch64, Linux / macOS / Windows); the `Code` of a
`#run,host` (`compiler_get_nodes`) is a `#run` directive without the modifier.

## Metaprogramming

```jai
// #insert: code made by #run (a string) or written with #code
unrolled :: (n: int) -> string { ... }   // "total += v[0]; total += v[1]; ..."
sum4 :: (v: [4]int) -> int { total := 0; #insert #run unrolled(4); return total; }
Vec :: struct { #insert #run "x, y, z: float;"; }

// #expand: inlined at each call; backticks reach the caller's scope
each_even :: (arr: []int, body: Code) #expand {
    `elem := 0;
    for arr  if it % 2 == 0 { `elem = it; #insert body; }
}
each_even(values, #code { total += elem; });

// #modify: runs when a polymorphic procedure is instantiated
add :: (a: $T, b: T) -> T #modify { if T == s16  T = s64; return true; } { return a + b; }
```

### `#code`, `#insert`, `#expand`, and `#modify`

* **`#code`**: `#code expr`, `#code { statements }`, and `#code` of one bare
  statement (`#code counter += 1;`, `#code n := 3;`, `#code if x print("x");`)
  are constants of type `Code`: the syntax stays unchecked until it is inserted.
  A `Code` value can be a constant, an argument (of a macro, or a `$`-baked
  parameter, which gives each piece of code its own instance), or passed through
  `#run`; it cannot be printed or converted to `Any`. A `Code` parameter takes
  the expression written as code: `check(x > 0)` passes `#code x > 0` when
  `check :: (c: Code) #expand` (when the callee is one procedure or macro rather
  than an overload set).
* **`#insert`**: `#insert x;` takes a `Code` or string constant (typically
  `#insert #run f();`). Each use checks a fresh copy. As a statement, the code
  is checked in the current scope, so its declarations are visible after the
  `#insert`; as an expression (`x := #insert "a * 2";`) it replaces the
  expression. It also works at top level (declarations, evaluated once the
  unit's own declarations are known) and in struct bodies (members, also in
  polymorphic structs). Strings are parsed as source text; errors in them point
  into a file named `<inserted at file.jai:LINE>`, followed by the `#insert`
  site.
  * `#insert -> string { body }` is short for
    `#insert #run () -> string { body }();` (also `-> Code`); in a polymorphic
    procedure or struct the body sees the compile-time parameters
    (`for 1..N ...`).
  * `#insert,scope() code` checks the code at the `#insert` (a macro's locals
    are visible to it) with the names where it was written behind those;
    `#insert,scope(target) code` checks it where `Code` constant `target` was
    written (`here :: #code 0;` in a macro: the macro's scope).
  * `#insert (remove = ..., break = ..., continue = ...) body;` (in a
    `for_expansion`) gives the code that `remove it`, `break`, and `continue` of
    the loop in the inserted body run instead (see
    [`for_expansion`](#for_expansion-and-remove)).
* **`#expand` macros**: `name :: (params) -> T #expand { ... }` is a macro:
  every call inlines a copy of the body. Parameters become locals of the caller,
  evaluated once, in order; `Code` parameters stay constants, so `#insert body;`
  works on them. Names in the body mean what they mean where the macro is
  declared; `` `x`` reads, assigns, or calls a name of the caller's scope, and
  `` `x := v;`` declares one there: at the top level of the body in the caller's
  scope; nested in the body (e.g. in its loop, as a `for_expansion` does) in
  that block, where `Code` from the caller inserted inside the block sees it. A
  plain `return v;` ends the expansion with value `v` (a macro can return
  several values, `-> int, int`, used like a procedure's:
  `q, r := divmod(17, 5);`); `` `return`` returns from the caller, which for a
  macro expanded by another macro is that macro's expansion. `` `defer`` (at the
  top level of the body) defers to the end of the caller's scope. `break` and
  `continue` work on the caller's loops, and in inserted code on the innermost
  loop (the macro's own, as in a `for_expansion`). `` `break`` and `` `continue``
  in the body (also inside the macro's own loops) break or continue the caller's
  innermost loop around the call. Macros can call macros; a compile-time
  parameter with `#if` ends recursion, and an expansion more than 100 levels
  deep is an error. Macros work in `#run` code too. Like polymorphic procedures,
  a macro's body is only checked where it is expanded.
  `Code` given to a macro is checked where it was written: it sees the caller's
  variables (and the backtick declarations the macro made there), and its
  `return` and backtick names are the caller's.
* **`#modify`**: `#modify { ... }` on a polymorphic procedure runs (in the
  interpreter) each time a call infers new bindings, with the type variables as
  `Type` variables. It returns a `bool`, optionally with a message
  (`return false, "why";`): `false` rejects the candidate, so overload
  resolution tries the others, and the message appears in the error. Assigning a
  type variable (`T = s64;`) changes the instance. Compile-time values (`$N`)
  are constants in it. A polymorphic struct can have one too, between its
  parameters and its body (`Acc :: struct ($T: Type) #modify { ... } { total: T; }`):
  it runs for each new set of parameters, can reject them (an error at the use),
  and `T = s64;` makes `Acc(u8)` the same type as `Acc(s64)`.
* **`#if`**: Takes a constant bool, number, or enum (`#if flags & .REVERSE`).

### Introspection Directives

* **`#procedure_of_call(f(args))`**: The procedure the call would call, as a
  constant procedure value, without calling it: the overload it picks, or the
  polymorphic instance it makes (with its compile-time arguments baked in, so
  `#procedure_of_call(scaled(3, 0))` of `scaled :: ($K: int, x: int)` is a
  `(s64) -> s64`). The arguments are typechecked but not evaluated; default
  arguments are not part of the value. It works in `#run` code too
  (`#run #procedure_of_call(square(2))(12)`). Macros, built-ins, and procedure
  values are errors.
* **`#caller_code`**: `code := #caller_code` as a parameter's default value (of
  type `Code`): each call that leaves the argument out passes the call itself as
  `Code`, meaning what it means where the call is. With an `#expand` macro, that
  gives assertion-style macros their call's text:
  ```jai
  check :: (ok: bool, code := #caller_code) #expand {
      if !ok  print("failed: %\n", #run expression_to_string(compiler_get_nodes(code)));
  }
  ```
* **Source locations (`#location`, `#caller_location`)**: `Source_Code_Location`
  (`fully_pathed_filename`, `line_number`, `character_number`) is visible
  everywhere.
  * `#location(x)` is a constant for where `x` is declared: a procedure (the
    first of an overload set), variable, constant, type, or module member
    (`Math.clamp`); any other expression gives where that expression starts.
    Built-ins (`int`, `print`, `array_add`) have no location and are an error.
  * `loc := #caller_location` is only allowed as a parameter's default value (of
    type `Source_Code_Location`): each call that leaves the argument out passes
    the location of the call (the callee's first character), which works with
    named arguments, overloads, `#run`, and macros. The location is an ordinary
    argument, so a polymorphic procedure gets no instance per call site. A call
    through a procedure value has no defaults and must pass the location
    (`p(#location(x))` or any `Source_Code_Location`).
  * Locations are where the call is written: a call in a macro body or a
    `for_expansion` reports the macro's line, a call in a body or `#code` the
    caller wrote reports that line, and text inserted from a string (which has
    no file of its own) reports the `#insert`. Files have an absolute path
    (diagnostics and `#file` keep the path as given); the embedded modules report
    their names, `<Basic>`, `<Math>`, `<preload>`, and `<core>`. Both are
    constants, usable in `#run` code and as `#run` results.

### `for_expansion` and `remove`

`for` over a value that is not an array or range calls the `#expand` macro
`for_expansion(value, body, flags)`, as in Jai:

```jai
for_expansion :: (list: *List($T), body: Code, flags: For_Flags) #expand {
    i := 0;
    while i < list.count {
        defer i += 1;
        #if flags & .POINTER  `it := *list.items[i];
        else                  `it := list.items[i];
        `it_index := i;
        #insert (remove = { list.items[i] = list.items[list.count - 1]; list.count -= 1; i -= 1; }) body;
    }
}
for list  print("% ", it);
for x, i: list  if x == 0  remove x;
```

* The body is the `Code`; `flags` (`For_Flags`: `POINTER` for `for *`, `REVERSE`
  for `for <`) is a constant, so `#if` can test it. A first parameter that takes
  a pointer gets the value's address (when an overload takes one). The loop has
  its own scope, where the macro's `` `it`` and `` `it_index`` are declared;
  with `for x, i:` they are named `x` and `i`.
* `break`, `continue`, and `return` in the body work as in other inserted code;
  `break x` leaves the loop named `x`, and `continue x` continues the macro's
  loop around the `#insert body;` of loop `x` (running the defers on the way).
* `remove it` in the body runs the `remove` code of the
  `#insert (remove = { ... }) body;` that inserted it, in the macro's scope;
  without one it is an error. In the same way
  `#insert (break = ..., continue = ...) body;` replaces a `break` or `continue`
  of the loop in the body (not inside a loop of the body's own;
  `break x` / `continue x` naming the loop's iterator too) with the given code,
  checked and run in the macro's scope: `break = { found = i; break; }`,
  `continue = skipped += 1` (the body goes on after it), `break = break outer`
  (a loop of the macro). Each option's value is a block or one statement without
  its `;`, the options are separated by commas, and each may be given once; any
  other name is an error.
* `remove it` (or `remove x` for a named iterator) in a `for` over a dynamic
  array or view (a variable) removes the current element by moving the last one
  into its place, as in Jai: the count shrinks, and going forward the moved
  element is visited next. Such a loop reads the array's count and data again on
  every iteration.

### Code as Data (`Compiler` and `Program_Print`)

With `#import "Compiler"`: `compiler_get_nodes(code)` returns the root
`*Code_Node` and all the nodes (each before the nodes inside it);
`compiler_get_code(root)` makes a `Code` value of a node tree (changed, or built
with `New(Code_Ident)` etc. with their `kind` set), which `#insert` takes.

The nodes are Jai's:
* `Code_Literal` (`value_type`, `_s64`, `_float64`, `_string`; `.STRUCT` with
  `struct_literal_info` (`type_expression`, `arguments`) for `T.{a, y = b}` and
  `.ARRAY` with `array_literal_info` (`element_type`, `array_members`) for
  `T.[a, b]`)
* `Code_Ident` (`name`, `resolved_declaration`; polymorphic names `$T` have
  `ident_flags` `.POLYMORPHIC`, `$T/X` its `constraint` `X`, and
  `$T/interface X` also `.INTERFACE`)
* `Code_Unary_Operator` / `Code_Binary_Operator` (`operator_type`: the character
  for one-character operators, else `Operator_Type`; member access is `.` and
  assignments `=`, `+=`, ... are binary operators; `..x` arguments are
  `Code_Unary_Operator` with `Operator_Type.SPREAD`)
* `Code_Procedure_Call` (`procedure_expression`, `arguments_unsorted`:
  `Code_Argument`s), `Code_Cast`, `Code_Array_Subscript`, `Code_If_Expression`,
  `Code_Block` (`statements`), `Code_Declaration` (`name`, `type_inst`,
  `expression`, `flags`)
* `Code_If` (also a switch, `if x == { case ...; }`: `if_flags` `.SWITCH` and
  `.COMPLETE`, with a `then_block` of `Code_Case`s: `condition` — null for
  `case;` — `more_conditions` for `case a, b;`, `then_block`, `owning_if`,
  `flags` `.THROUGH`; `#if` is a `Code_If` with the ojay flag `.STATIC` whose
  branches are `Code_Block`s that open no scope and `else #if` is an
  `else_block` holding the next `Code_If`)
* `Code_While`, `Code_For`, `Code_Return`, `Code_Break_Continue`, `Code_Defer`,
  `Code_Using` (for `using x;`; `using x := ...;` is a `Code_Declaration` with
  `.USING`), `Code_Push_Context` (`context_expression`, `block`), `Code_Remove`
  (`remove it;`: `name`), `Code_Asm` (`#asm { ... }`: `text`, the instructions
  as written)
* `Code_Directive` (`name`, `expression`: `#run`, `#insert`, `#code`,
  `#location`, `#exists`, `#procedure_of_call`, `#bake_arguments`,
  `#bake_constants`, `#type,distinct` / `isa`, `#caller_location`,
  `#procedure_name`, `#this`; `#import "M"` (`B :: #import "Basic";`, or as a
  statement), `#load "f"`, `#library "l"`, and `#system_library "l"` with the
  name as a string `Code_Literal`, which `compiler_get_code` keeps only as it
  was, since modules and files are loaded before compile time; `#run,host` and
  `#run,stallable` have the ojay `directive_flags` `.HOST` / `.STALLABLE`; every
  `#insert` is a `Code_Directive_Insert`, whose `remove_block`, `break_block`,
  and `continue_block` are the options of `#insert (remove = ..., break = ...,
  continue = ...) body;`, and `#assert cond, "message";` a
  `Code_Directive_Assert` with its `message`)
* `Code_Type_Instantiation` for type expressions other than names (`inst_flags`
  `.POINTER` with `pointer_to`, `.ARRAY_VIEW` / `.ARRAY_FIXED` / `.ARRAY_DYNAMIC`
  with `array_element_type` and `array_dimension`, `.PROCEDURE` and `.C_CALL`
  with `argument_types`, `return_types`, and `variadic_index`; `result` is the
  type it denotes)
* `Code_Procedure_Header` for procedure literals (`name`, `procedure_flags`
  `.POLYMORPHIC` / `.MACRO` / `.FOREIGN` / `.C_CALL` / `.COMPILER`, `arguments`
  and `returns` as `Code_Declaration`s — an argument's `flags` say `.USING`,
  `.VARARGS`, `.BAKED` for `$x`, `.AUTO_BAKED` for `$$x`; its default value is
  the `expression` — and `body_or_null`, a `Code_Procedure_Body` with its
  `header` and `block`; a short lambda `(x) => x * 2` or `x => x * 2` has the
  ojay flag `.SHORT_LAMBDA` and a body whose block is one `Code_Return` of the
  expression, and its arguments may have neither `type_inst` nor `expression`;
  `#insert -> string { ... }` is an `#insert` whose expression is a header with
  the ojay flag `.INSERT_GENERATOR`: no arguments, the result type, the body;
  `#no_call` and `#entry_point` set `.NO_CALL` and `.ENTRY_POINT`)
* `Code_Struct` for `struct { ... }` / `union { ... }` (`block`: the members, as
  `Code_Declaration`s with `.IS_CONSTANT` for constants, `.USING` for `using`
  members, `.AS` for `#as`, `alignment` for `#align N`, and their `notes`;
  anonymous members `union { ... }` are a `Code_Declaration` without a name
  whose `type_inst` is the `Code_Struct`; `Code_Compound_Declaration`s for
  `x, y: float;`; `Code_Directive`s `#place m;` named `"place"` with
  `expression` the `Code_Ident` `m`, and `#insert x;`; `arguments_block`: a
  polymorphic struct's parameters; `struct_flags` `.UNION`, `notes`,
  `defined_type`)
* `Code_Enum` for `enum` / `enum_flags` (`internal_type`, `enum_type_flags`
  `.FLAGS`, `notes`, `defined_type`, and a `block` of `Code_Declaration`s: each
  member's name, the value written as `expression`, its notes)
* `Code_Compound_Declaration` for declarations of several names
  (`a, b := 1, 2;`, `q, r := divide(7, 2);`, `x, y: float;`: `members`, a
  `Code_Declaration` per name with its own `type`, and
  `comma_separated_assignment`, a `Code_Comma_Separated_Arguments` of the values
  written; identifiers that name a member resolve to it) and parallel
  assignments (`a, b = b, a;`: a `Code_Binary_Operator` `=` whose `left` and
  `right` are `Code_Comma_Separated_Arguments`)
* Backtick names (`` `x``, `` `x := 1;``, `` `return``, `` `break``,
  `` `continue``, `` `defer``) carry the ojay `node_flags` `.BACKTICK`.

What the nodes do not show (`#foreign`'s library, `#modify`, `#program_export`,
...) `compiler_get_code` takes from the procedure or struct the header was made
from. Every kind of syntax has a node type; `.OTHER` (an ojay kind) is what a
node made with `New(Code_Node)` and no kind has, which `compiler_get_code`
refuses.

`get_children(node)` lists a node's children. The nodes are typechecked where
the code was written: each has its `type` (constants their default type: `s64`,
`float32`), and an identifier's `resolved_declaration` is the `Code_Declaration`
of what it names (a local, a global, a procedure, another module's declaration,
or a declaration in the code itself; null for built-in names), so a macro can
look at its argument's type (`compiler_get_nodes(c).type`). Each statement of a
block is checked on its own; one that does not check there (it uses names a
macro declares in its caller, or undeclared ones) leaves its nodes with a null
`type`. Checking the code there runs nothing and generates nothing; the code
itself is checked again where it is inserted.

With `#import "Program_Print"`, `print_expression(builder, node)` and
`expression_to_string(node)` turn nodes back into source text (with only the
parentheses needed), as in the classic assert that prints its condition.

### The Message Loop

A top-level `#run,stallable` (`#run,stallable { ... }`) runs once the program's
declarations are resolved, before procedure bodies are checked. With
`compiler_begin_intercept(get_current_workspace())` it gets messages from
`compiler_wait_for_message()`, in this order:

1. `.IMPORT` (`Message_Import`: `module_name`, `fully_pathed_filename`) for each
   imported module and `.FILE` (`Message_File`: `fully_pathed_filename`,
   `enclosing_import`, null for the main program's files) for each file of the
   program and the modules (the modules that come with ojay are named `<Basic>`
   etc.), then `.PHASE` `ALL_SOURCE_CODE_PARSED`.
2. `.TYPECHECKED` (`Message_Typechecked`):
   * `declarations`: `Typechecked(Code_Declaration)`s — the top-level
     declarations of the main program and of the modules it imports, with
     `type`, `notes` (procedure notes, `test :: () @test { }`, and struct
     notes), `enclosing_load` (its file's `Message_File`, whose
     `enclosing_import` tells a module's declarations from the program's; null
     for the built-in modules `Basic`, `Math`, and `Hardware`), and as
     `expression` a `Code_Procedure_Header` (with its `arguments` and
     `returns`), a `Code_Struct` (`defined_type: *Type_Info_Struct`), or the
     value, as typechecked nodes.
   * `procedure_bodies`: `Typechecked(Code_Procedure_Body)`s — each procedure
     body checked since the previous message (the program's, its modules' that
     are used, polymorphic instances, and the compile-time ones), with its
     `header` (the same node as the declaration's, now with `body_or_null` set;
     `enclosing_load` on the header and the body) and its `block` as typechecked
     nodes, in which the parameters resolve to the header's `arguments`.
   * Then `.PHASE` `TYPECHECKED_ALL_WE_CAN`. Each round checks the bodies whose
     names are all declared; a body that uses a name the message loop has not
     added yet waits for it, and the bodies still waiting when a round adds
     nothing are checked then (and reported, with another
     `TYPECHECKED_ALL_WE_CAN`).
   * `add_build_string(source)` adds top-level code to the program, and
     `add_build_file(path)` a file (relative to the file of the call); either is
     compiled before the next message and reported in the next `.IMPORT`s (for
     the modules it imports that were not imported yet), `.FILE`s (its
     `<build string N from ...>` file, or the file and what it `#load`s), and
     `.TYPECHECKED`, so procedure bodies can use what a metaprogram generates (a
     test runner for `@test` procedures, a serializer per `@serialize` struct).
     Both also work in a plain top-level `#run`: the code is compiled right
     after that `#run`. Their `#import` and `#load` work as in any file (a build
     string's are relative to the main program's directory); a module that adds
     to the `Context` (`#add_context`) can only be imported that way before the
     context is first used.
3. Once a round adds nothing: the rest of the program is checked and its code
   generated, `.PHASE` `ALL_TARGET_CODE_BUILT`; then `PRE_WRITE_EXECUTABLE` and,
   after the output file is written, `POST_WRITE_EXECUTABLE` (`executable_name`:
   the output file, an object file since ojay does not link;
   `executable_write_failed`); then `.COMPLETE` (repeated if asked again).
   `add_build_string` after `ALL_TARGET_CODE_BUILT` is an error.

A loop that stops reading early leaves the rest to the compiler, which then
generates and writes the program as usual. (Difference from Jai: a message loop
cannot be `#run,host`; see [`#run,host`](#runhost).)

### Workspaces

* `compiler_create_workspace(name)` (in any compile-time code) makes another
  program, which `add_build_string(source, w)` and `add_build_file(path, w)`
  fill (a relative path is relative to the file of the call; `#load` / `#import`
  in a build string are relative to the main program's directory). After the
  current program's object file is written, the compiler compiles each workspace
  that something was added to into an object file of its own, with the same
  target and options: `get_build_options(w)` / `set_build_options(options, w)`
  give its `Build_Options` `output_executable_name` (the name without the
  extension; default `<main object>_workspace<N>`) and `output_path` (default:
  the main object's directory). The compiler still only writes object files;
  linking them together is up to the build. `get_current_workspace()` is `1` for
  the program on the command line and the workspace's number inside one (which
  can have its own message loop). An error in a workspace is reported with the
  place that created it.
* **Intercepting a workspace**: After `compiler_begin_intercept(w)` (from any
  compile-time code, typically a plain `#run`, as in Jai's build programs),
  `compiler_wait_for_message()` gives workspace `w`'s messages
  (`message.workspace` is `w`), in the order described above, while `w` is
  compiled: the first message starts its compilation, and each one after that
  continues it. `add_build_string(s, w)` and `add_build_file(path, w)` add code
  to it, compiled before its next message, so a metaprogram can generate code
  from the declarations of the program it builds. `w` is still compiled into its
  own object file (`PRE_WRITE_EXECUTABLE` / `POST_WRITE_EXECUTABLE` give its
  name). Its messages point to the compiler's own data: its `Type_Info`s are the
  ones the metaprogram sees (`proc.argument_types[0] == type_info(s32)`), and
  its `Code_Node`s work like the current workspace's. A loop that ends early
  (`compiler_end_intercept`) leaves the rest to the compiler, which finishes `w`
  after the current program, with what was added meanwhile. An error in `w`
  stops the compilation (reported with the place that made `w`). `w` cannot have
  a message loop of its own then, and its build options must be set before its
  first message.
* **Intercepting multiple workspaces**: Several workspaces can be intercepted at
  once — several made with `compiler_create_workspace`, and with them the
  current one in a `#run,stallable`. `compiler_wait_for_message()` then takes
  turns among them, one message of each in the order `compiler_begin_intercept`
  named them (`message.workspace` says whose), so their compilations go on side
  by side and code added to one (`add_build_string(s, w)`) is compiled before
  that one's next message. A workspace that gave its `.COMPLETE` gives no more;
  once all of them have, `.COMPLETE` comes again, so a loop counts the
  `.COMPLETE`s to know when to stop. `compiler_end_intercept(w)` takes one out of
  the turns.

```jai
#run {
    w := compiler_create_workspace("Target");
    compiler_begin_intercept(w);
    add_build_file("main.jai", w);
    while true {
        message := compiler_wait_for_message();
        if message.kind == .TYPECHECKED { ... add_build_string(generated, w); ... }
        if message.kind == .COMPLETE  break;
    }
    compiler_end_intercept(w);
}
```

```jai
#run {
    w := compiler_create_workspace("Library");
    options := get_build_options(w);
    options.output_executable_name = "library";   // -> library.o next to the main object
    set_build_options(options, w);
    add_build_file("library_part.jai", w);
    add_build_string("square :: (x: s32) -> s32 #c_call #program_export \"square\" { return x * x; }", w);
}
```

**Differences from Jai (metaprogramming)**: `assert` is a built-in rather than a
macro; the embedded modules report names rather than paths; a string inserted
inside a macro resolves names in the macro's scope (the insertion point), while
inserted `Code` follows the rules above.
