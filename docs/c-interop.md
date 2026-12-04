# C Interop and ABI

```jai
libc :: #system_library "libc";
div_t :: struct { quot, rem: s32; }
div :: (numer: s32, denom: s32) -> div_t #foreign libc;   // a C function

Vec3 :: struct { x, y, z: float32; }
scale :: (v: Vec3, k: float32) -> Vec3 #c_call { return .{v.x * k, v.y * k, v.z * k}; }
apply :: (f: (Vec3, float32) -> Vec3 #c_call, v: Vec3) -> Vec3 #foreign;  // C calls f back
on_event :: (e: Event) -> s32 #c_call #program_export "app_on_event" { ... }  // C calls it by name
```

## Calling Conventions and Declarations

* **`#foreign` and `#c_call`**: `#foreign` procedures are C functions; `#c_call`
  procedures are Jai procedures with the C calling convention, which C can call
  through a function pointer (a procedure value) or, with `#program_export`
  (optionally `#program_export "symbol"`), by name. Calling a `#c_call`
  procedure from Jai, directly or through a value of a `#c_call` procedure type,
  uses the C convention too. `#c_call` procedures have no context and no hidden
  parameter, so the C prototype is exactly the Jai signature (see
  [`#Context`](context-and-allocators.md#c-callbacks-and-context) to establish a
  context inside a C callback).
* **`#elsewhere` procedures**:
  `f :: (x: int) -> int #elsewhere [library] ["symbol"];` declares a procedure
  defined in another object compiled by ojay, with ojay's calling convention
  (any parameter and result types, several results, default arguments, procedure
  values). That object exports it with `#program_export` (optionally
  `#program_export "symbol"`) without `#c_call`: an external symbol with ojay's
  convention rather than C's. The symbol is the procedure's name unless given;
  both sides must declare the same signature (and the same types). `#elsewhere`
  procedures cannot be `#c_call` (C functions are `#foreign`), polymorphic, or
  macros, and cannot be called at compile time. Each object has its own context,
  temporary storage, and globals.
* **`#elsewhere` global variables**:
  `name: T #elsewhere [library] ["symbol"];` declares a global variable defined
  outside the program (by C code or a library, as `extern T name;` in C):
  `environment: **u8 #elsewhere libc "environ";`. The symbol is the variable's
  name unless given. It has no value of its own and does not exist at compile
  time (`#run` code that uses it is an error).

## Types Across the C Boundary

* **Allowed types**: Parameters and results can be integers, floats, `bool`,
  enums, pointers, procedure values, structs (nested, with fixed arrays), and
  unions. A Jai struct has the C layout of the same members in order: write the
  C side as `typedef struct { int8_t a; double d; } ID;` for
  `ID :: struct { a: s8; d: float64; }`; `bool` is C's `bool`, an `enum u8` is a
  `uint8_t`, `[3]u8` is `uint8_t name[3]`. Inside a struct, a `string` or `[]T`
  member is `struct { int64_t count; T *data; }` and an `Any` is two pointers.
* **Rejected types**: Not C types, so rejected as a parameter or result:
  `string`, array views, dynamic arrays, `Any`, `Type`, and fixed arrays (C
  passes arrays as pointers; put the array in a struct). Also rejected: more
  than one return value.
* **String literals**: A string constant (a literal, or a constant declared with
  one) converts to `*u8`: it is zero-terminated, so `open("/tmp/x", O_RDONLY)`
  works. A string variable does not (pass `s.data` of a constant, or
  `to_c_string(s)`).
* **C varargs**: A `#foreign` procedure or `#c_call` procedure type whose last
  parameter is `args: ..` (or `..Any`), like
  `printf :: (format: *u8, args: ..) -> s32 #foreign libc;`, takes any number of
  further arguments, passed as C passes them: integers narrower than 32 bits and
  bools as `int`, `float32` as `double`, an integer constant as `int` if it fits
  (as in C), else `s64`; pointers and wider integers as they are. Strings,
  structs, and arrays cannot be passed (pass `s.data` or `to_c_string(s)`). On
  Arm the whole call uses the base (soft-float) convention, as C does for
  variadic functions. `#c_call` procedure definitions written in Jai cannot be
  variadic.
* **Layout modifiers**: Structs with `#align` members are C structs with
  `_Alignas` members, and overlapping `#place` members are an anonymous union in
  C (`a: s64; #place a; lo, hi: u32;` is
  `struct { union { int64_t a; struct { uint32_t lo, hi; }; }; }`); both pass by
  value as clang and GCC pass those (`tests/run/c_abi_layout.c` checks the
  layout with `_Static_assert`). `void` members take no space. Distinct types
  are passed as their base type.
* **Empty structs**: Empty structs (`struct {}`) are what GNU C makes of
  `struct {}`: size 0, and as a parameter or result they take no register or
  stack slot (as with clang and GCC; C++ would give them size 1).

## Target C ABI Lowering

The lowering follows each target's C ABI exactly as clang does, so C code
compiled with clang or GCC links with it:

* **x86-64 Linux (System V AMD64 psABI 3.2.3)**: Each eightbyte of a struct of
  up to 16 bytes is classified INTEGER or SSE and passed in general or `xmm`
  registers (`{float, float, float}` becomes `<2 x float>, float`); larger
  structs, and structs that no longer fit in the remaining registers (6 integer,
  8 SSE), are copied to the stack (`byval`); results over 16 bytes are written
  to memory the caller passes (`sret`).
* **Arm Cortex-M33 with hard float (AAPCS32 §5.3.5, §6.4–6.5, VFP variant)**:
  Homogeneous aggregates of 1 to 4 `float32`s or 1 to 4 `float64`s go in VFP
  registers (`s0`–`s15` / `d0`–`d7`) and come back in them; other structs are
  passed as 4-byte (or 8-byte, if 8-aligned) words in `r0`–`r3` and then on the
  stack, split between them if needed (over 64 bytes `byval`). Results of up to
  4 bytes come back in `r0`, larger ones through `sret`.
* **RISC-V `ilp32` (ESP32-C6, soft float; RISC-V psABI integer calling
  convention)**: Structs of up to 8 bytes in one or two registers (or a register
  and the stack); larger ones by reference to a copy the caller makes; results
  up to 8 bytes in `a0`/`a1`, larger ones through `sret`.
* **RISC-V `ilp32f` / `ilp32d`** (`--features +m,+a,+c,+f[,+d] --abi
  ilp32f|ilp32d`, for chips with an FPU): Additionally floats (up to 32 / 64
  bits) in `fa0`–`fa7`, and structs of one float, two floats, or a float and an
  integer (nested structs and arrays flattened) in FP and integer registers
  while enough are free, as the psABI's hardware floating-point convention says.
  Such programs link with the generic RISC-V runtimes
  `libojayrt_riscv32_ilp32f.a` / `libojayrt_riscv32_ilp32d.a` (see
  [Linking](usage.md#linking)); the ESP32-C6's runtime is `ilp32`.
* **AArch64 Linux** (`--target aarch64-unknown-linux-gnu` with any ojay
  compiler; AAPCS64): Homogeneous aggregates of 1–4 floats or doubles in
  `v0`–`v7`, other structs of up to 16 bytes in one or two `x` registers (as
  pointers when they are only pointers), larger ones by reference to a copy the
  caller makes, and results through `x8` (`sret`). Programs link with the hosted
  runtime `libojayrt_aarch64_hosted.a` (see [Linking](usage.md#linking)).
* **Small integers and `bool`**: Integers narrower than 32 bits and `bool` are
  sign- or zero-extended as C expects (`signext` / `zeroext`; on AArch64 the
  callee extends them).
* **Other targets**: On a `--target` triple not listed above, only scalars may
  cross the C boundary.

## Verification

The classification lives in `src/abi.cpp`. `tools/check_c_abi.py`:
1. Compiles the same C/Jai prototypes with `clang` and with each ojay compiler
   and compares the LLVM IR signatures (about 100 per target).
2. Compiles the runtime with `clang` for each runtime library (using the CMake
   flags, `ilp32f` / `ilp32d` included) and checks that every `__ojay_*` entry
   point declared by a compiled program matches the runtime's signature.
3. Checks module `POSIX` against the C headers of each of its targets (the
   host's for x86-64, the `aarch64-linux-gnu` cross glibc's for AArch64), as
   well as the shipped Linux modules (`SDL3`, `EGL`, `Vulkan`, `Wayland`, `X11`,
   `FreeType`, `GL`, `GLES3`), verifying struct sizes and member offsets,
   constant values, and function signatures.

`tests/run/c_abi.jai` with `c_abi.c` tests both call directions at runtime
against GCC-compiled C.

For generating Jai bindings automatically from C headers, see
[`tools/c2jai.py`](graphics.md#generating-c-bindings-toolsc2jaipy).
