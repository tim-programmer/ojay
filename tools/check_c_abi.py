#!/usr/bin/env python3
"""Checks the C calling convention of ojay's #c_call / #foreign procedures
against clang's.

For each case below, the same type is written in C and in Jai. The script
compiles C prototypes with clang and Jai declarations (`#foreign`) and
definitions (`#c_call #program_export`) with each ojay compiler to LLVM IR,
then compares the function signatures: the coerced parameter and result types,
how they are split into IR arguments, and the byval / sret / align /
signext / zeroext attributes. Named struct types are compared by their
flattened scalar contents, so clang's `%struct.F3` and ojay's `%F3` match.

    tools/check_c_abi.py [--build-dir build] [-v]

It also checks the interface between compiled programs and each runtime
library: the runtime (runtime/ojay_runtime.c) is compiled with clang for each
library's target and flags (as CMakeLists.txt builds it), a program that uses
the runtime's entry points (printing, allocation, separate heaps, arrays,
console input, arguments, assert, threads, the File module) is compiled with
the matching ojay compiler and ABI, and every `__ojay_*` function the program
declares must have the signature the runtime defines it with. That covers the
RISC-V ilp32f / ilp32d libraries, whose floating-point ABI differs.

Finally it checks the POSIX module (src/modules/POSIX.jai) against the C
headers, for each target it supports: x86-64 Linux (the host's headers) and
AArch64 Linux (the aarch64-linux-gnu cross C library's): every struct's size
and its members' offsets and sizes (from clang's IR of a C file, and from the
module's own type information at compile time for that target), every
constant's value, and every #foreign function's signature (clang's
declaration from the headers against ojay's).

This is a development check, separate from the compilers; the run tests
(tests/run/c_abi*.jai with their .c files) check the same lowering by
executing it.
"""
import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

TARGETS = {
    "x86_64": ("ojay-x86_64", ["--target=x86_64-pc-linux-gnu"]),
    "arm32": ("ojay-arm32", ["--target=thumbv8m.main-none-eabihf", "-mcpu=cortex-m33", "-mfloat-abi=hard",
                             "-mfpu=fpv5-sp-d16"]),
    "riscv": ("ojay-riscv", ["--target=riscv32-unknown-none-elf", "-march=rv32imac", "-mabi=ilp32"]),
    # Other ABIs of the same compilers, and targets without a compiler of their own.
    "riscv-ilp32f": ("ojay-riscv", ["--target=riscv32-unknown-none-elf", "-march=rv32imafc", "-mabi=ilp32f"],
                     ["--features", "+m,+a,+c,+f", "--abi", "ilp32f"]),
    "riscv-ilp32d": ("ojay-riscv", ["--target=riscv32-unknown-none-elf", "-march=rv32imafdc", "-mabi=ilp32d"],
                     ["--features", "+m,+a,+c,+f,+d", "--abi", "ilp32d"]),
    "aarch64": ("ojay-x86_64", ["--target=aarch64-unknown-linux-gnu"], ["--target", "aarch64-unknown-linux-gnu"]),
}

# The runtime libraries (CMakeLists.txt: ojay_add_runtime): library, ojay
# target (above), clang flags[, further ojay flags: the RTOS ones' --os].
RT_COMMON = ["-std=c11", "-O0", "-ffreestanding", "-fno-stack-protector"]  # (-O0: no inferred attributes)
RUNTIMES = [
    ("x86_64_hosted", "x86_64", ["--target=x86_64-pc-linux-gnu", "-fPIC", "-DOJAY_PLATFORM_LINUX_HOSTED"]),
    ("x86_64_freestanding", "x86_64", ["--target=x86_64-pc-linux-gnu", "-fno-pic",
                                       "-DOJAY_PLATFORM_LINUX_FREESTANDING"]),
    ("arm32_baremetal", "arm32", ["--target=thumbv8m.main-none-eabihf", "-mcpu=cortex-m33", "-mfloat-abi=hard",
                                  "-mfpu=fpv5-sp-d16", "-fshort-enums", "-DOJAY_PLATFORM_CORTEXM"]),
    ("arm32_freertos", "arm32", ["--target=thumbv8m.main-none-eabihf", "-mcpu=cortex-m33", "-mfloat-abi=hard",
                                 "-mfpu=fpv5-sp-d16", "-fshort-enums", "-DOJAY_PLATFORM_CORTEXM",
                                 "-DOJAY_RTOS_FREERTOS"], ["--os", "freertos"]),
    ("arm32_zephyr", "arm32", ["--target=thumbv8m.main-none-eabihf", "-mcpu=cortex-m33", "-mfloat-abi=hard",
                               "-mfpu=fpv5-sp-d16", "-fshort-enums", "-DOJAY_PLATFORM_CORTEXM",
                               "-DOJAY_RTOS_ZEPHYR"], ["--os", "zephyr"]),
    ("riscv32_esp32c6", "riscv", ["--target=riscv32-unknown-none-elf", "-march=rv32imac_zicsr_zifencei",
                                  "-mabi=ilp32", "-DOJAY_PLATFORM_ESP32C6"]),
    ("riscv32_ilp32f", "riscv-ilp32f", ["--target=riscv32-unknown-none-elf", "-march=rv32imafc_zicsr_zifencei",
                                        "-mabi=ilp32f", "-DOJAY_PLATFORM_RISCV_GENERIC"]),
    ("riscv32_ilp32d", "riscv-ilp32d", ["--target=riscv32-unknown-none-elf", "-march=rv32imafdc_zicsr_zifencei",
                                        "-mabi=ilp32d", "-DOJAY_PLATFORM_RISCV_GENERIC"]),
]

# A program that reaches the runtime's entry points.
RUNTIME_USER = r"""
#import "Basic";
#import "Console";
#import "Thread";
#import "File";
Wide :: struct { v: [4] float32 #align 64; }
worker :: (t: *Thread) -> s64 { thread_yield(); return 1; }
main :: () {
    x: float64 = 1.5;
    print("% %\n", x, "s");
    s := sprint("%", 3);
    write_string(s, true);
    p := alloc(10);
    p = realloc(p, 20, 10);
    free(p);
    w := New(Wide);
    a: [..] int;
    array_add(*a, 1);
    array_reserve(*a, 10);
    c := to_c_string(s);
    args := get_command_line_arguments();
    heap := default_allocator_proc(.CREATE_HEAP, 0, 0, null, null);
    q := alloc(8, Allocator.{default_allocator_proc, heap});
    buffer: [16] u8;
    n := console_read(buffer.data, buffer.count);
    v: s64;
    compare_and_swap(*v, 0, 1);
    t: Thread;
    thread_init(*t, worker);
    thread_start(*t);
    thread_is_done(*t, -1);
    thread_deinit(*t);
    thread_set_time_slice(1);
    m: Mutex;
    init(*m); lock(*m); unlock(*m); destroy(*m);
    sem: Semaphore;
    init(*sem, 1); signal(*sem); wait_for(*sem, 10); destroy(*sem);
    ok := file_exists("x");
    assert(s == "3", "x is %", x);
    if a[args.count] == 0  exit(2);
}
"""

# (name, C members, Jai members). Each gets `T f_T(T x)` and a callback `g_T`.
TYPES = [
    ("S1", "int8_t a;", "a: s8;"),
    ("S2", "int16_t a;", "a: s16;"),
    ("S3", "int8_t a, b, c;", "a, b, c: s8;"),
    ("S4", "int32_t a;", "a: s32;"),
    ("S8", "int32_t a, b;", "a, b: s32;"),
    ("S12", "int32_t a, b, c;", "a, b, c: s32;"),
    ("S16", "int32_t a, b, c, d;", "a, b, c, d: s32;"),
    ("S24", "int64_t a, b, c;", "a, b, c: s64;"),
    ("S64", "int32_t a[16];", "a: [16]s32;"),
    ("S72", "int32_t a[18];", "a: [18]s32;"),
    ("L", "int64_t a;", "a: s64;"),
    ("HB", "int16_t a; int8_t b;", "a: s16; b: s8;"),
    ("A5", "uint8_t a[5];", "a: [5]u8;"),
    ("P", "void *p;", "p: *void;"),
    ("PP", "void *p, *q;", "p, q: *void;"),
    ("PI", "void *p; int32_t i;", "p: *void; i: s32;"),
    ("BB", "bool a, b;", "a, b: bool;"),
    ("EN", "uint8_t e; int16_t f;", "e: En8; f: En16;"),
    ("FI", "float f; int32_t i;", "f: float32; i: s32;"),
    ("CF", "int8_t x; float f;", "x: s8; f: float32;"),
    ("DD", "double a, b;", "a, b: float64;"),
    ("F1", "float a;", "a: float32;"),
    ("F2", "float a, b;", "a, b: float32;"),
    ("F3", "float a, b, c;", "a, b, c: float32;"),
    ("F4", "float a, b, c, d;", "a, b, c, d: float32;"),
    ("F5", "float a, b, c, d, e;", "a, b, c, d, e: float32;"),
    ("D1", "double a;", "a: float64;"),
    ("D3", "double a, b, c;", "a, b, c: float64;"),
    ("D4", "double a, b, c, d;", "a, b, c, d: float64;"),
    ("ID", "int8_t a; double d;", "a: s8; d: float64;"),
    ("FD", "float a; double b;", "a: float32; b: float64;"),
    ("F4A", "float a[4];", "a: [4]float32;"),
    ("FAD", "float a[2]; double d;", "a: [2]float32; d: float64;"),
    ("DAF", "double a[2]; float f;", "a: [2]float64; f: float32;"),
    ("NF", "F2 v; float z;", "v: F2; z: float32;"),
    ("NI", "S3 s; int8_t t; S8 u;", "s: S3; t: s8; u: S8;"),
    ("E", "", ""),
    ("EI", "E e; int32_t a;", "e: E; a: s32;"),
    ("FEF", "float a; E e; float b;", "a: float32; e: E; b: float32;"),
    ("SU", "int32_t a; UFI u;", "a: s32; u: UFI;"),
    ("SUF", "float a; UFF u;", "a: float32; u: UFF;"),
    ("STR", "int64_t count; uint8_t *data;", "s: string;"),
    # #align members (C11 _Alignas) and #place overlaps (anonymous unions in C).
    ("AL8", "uint8_t a; _Alignas(8) uint8_t b;", "a: u8; b: u8 #align 8;"),
    ("ALS", "_Alignas(16) uint8_t x;", "x: u8 #align 16;"),
    ("AL16", "uint8_t tag; _Alignas(16) uint8_t x; int32_t y;", "tag: u8; x: u8 #align 16; y: s32;"),
    ("AL32", "_Alignas(32) int32_t x;", "x: s32 #align 32;"),
    ("ALF", "float a; _Alignas(8) float b;", "a: float32; b: float32 #align 8;"),
    ("ALD", "_Alignas(16) double a; double b;", "a: float64 #align 16; b: float64;"),
    ("ALI", "int32_t a; _Alignas(8) int32_t b;", "a: s32; b: s32 #align 8;"),
    ("PL", "union { int64_t a; double b; };", "a: s64; #place a; b: float64;"),
    ("PL2", "union { int64_t a; struct { uint32_t lo, hi; }; };", "a: s64; #place a; lo: u32; hi: u32;"),
    ("PLF", "union { float a; float b; }; float c;", "a: float32; #place a; b: float32; c: float32;"),
    ("PLD", "union { double d; struct { float x, y; }; };", "d: float64; #place d; x, y: float32;"),
    ("PLP", "union { void *p; uint64_t n; }; int32_t i;", "p: *void; #place p; n: u64; i: s32;"),
    ("PLB", "union { int8_t c; int32_t w; }; int16_t s;", "c: s8; #place c; w: s32; s: s16;"),
    ("VM", "int32_t a; int32_t b;", "a: s32; m: void; b: s32;"),
    ("DS", "float a, b;", "v: Dist_F2;"),
]
UNIONS = [
    ("UFI", "float f; int32_t i;", "f: float32; i: s32;"),
    ("UFF", "float f; float g[2];", "f: float32; g: [2]float32;"),
    ("UFD", "float f; double d;", "f: float32; d: float64;"),
    ("UIL", "int8_t c; int64_t l;", "c: s8; l: s64;"),
]

# Extra prototypes: (C, Jai). Structs after enough scalars to run out of registers.
EXTRA = [
    ("void x_spill_int(int a, int b, int c, int d, int e, S16 s);",
     "x_spill_int :: (a: s32, b: s32, c: s32, d: s32, e: s32, s: S16) #foreign;"),
    ("void x_spill_int6(int a, int b, int c, int d, int e, int f, S8 s, S8 t);",
     "x_spill_int6 :: (a: s32, b: s32, c: s32, d: s32, e: s32, f: s32, s: S8, t: S8) #foreign;"),
    ("void x_spill_sse(double a, double b, double c, double d, double e, double f, double g, double h, DD s, F1 t);",
     "x_spill_sse :: (a: float64, b: float64, c: float64, d: float64, e: float64, f: float64, g: float64, "
     "h: float64, s: DD, t: F1) #foreign;"),
    ("S24 x_sret_spill(int a, int b, int c, int d, int e, S16 s);",
     "x_sret_spill :: (a: s32, b: s32, c: s32, d: s32, e: s32, s: S16) -> S24 #foreign;"),
    ("void x_hfa_spill(F4 a, F4 b, F4 c, F4 d, F4 e);",
     "x_hfa_spill :: (a: F4, b: F4, c: F4, d: F4, e: F4) #foreign;"),
    ("void x_mixed(int8_t a, S3 b, float c, DD d, uint16_t e, ID f, bool g);",
     "x_mixed :: (a: s8, b: S3, c: float32, d: DD, e: u16, f: ID, g: bool) #foreign;"),
    ("S1 x_noargs(void);", "x_noargs :: () -> S1 #foreign;"),
    ("void x_empty(E a, int b, E c);", "x_empty :: (a: E, b: s32, c: E) #foreign;"),
]


def sources():
    c = ["#include <stdint.h>", "#include <stdbool.h>"]
    jai = ["En8 :: enum u8 { A; B; }", "En16 :: enum s16 { A :: -1; B; }", "Dist_F2 :: #type,distinct F2;"]
    order = TYPES[:]
    # C needs definitions before use; the unions come before SU and SUF.
    for name, cm, jm in UNIONS:
        c.append(f"typedef union {{ {cm} }} {name};")
        jai.append(f"{name} :: union {{ {jm} }}")
    for name, cm, jm in order:
        c.append(f"typedef struct {{ {cm} }} {name};")
        jai.append(f"{name} :: struct {{ {jm} }}")
    names = [n for n, _, _ in UNIONS] + [n for n, _, _ in order]
    refs = []
    for n in names:
        c.append(f"{n} f_{n}({n} x) {{ return x; }}")
        jai.append(f"f_{n} :: (x: {n}) -> {n} #foreign;")
        jai.append(f"g_{n} :: (x: {n}) -> {n} #c_call #program_export {{ return x; }}")
        refs.append(f"f_{n}")
    for cp, jp in EXTRA:
        # clang only emits prototypes that are used; definitions it always emits.
        rt = cp.split(" ")[0]
        c.append(cp[:-1] + (" {}" if rt == "void" else f" {{ {rt} r = {{0}}; return r; }}"))
        jai.append(jp)
        refs.append(jp.split(" ")[0])
    jai.append("main :: () {")
    for r in refs:
        jai.append(f"    {r}_ref := {r};")
    jai.append("}")
    return "\n".join(c) + "\n", "\n".join(jai) + "\n", names


# ---- LLVM IR signature parsing

def split_top(s, sep=","):
    out, depth, cur = [], 0, ""
    for ch in s:
        if ch in "([{<":
            depth += 1
        elif ch in ")]}>":
            depth -= 1
        if ch == sep and depth == 0:
            out.append(cur)
            cur = ""
        else:
            cur += ch
    if cur.strip():
        out.append(cur)
    return [x.strip() for x in out]


def parse_type(s, i=0):
    """Returns (type tree, next index). Trees: str scalar, ('struct', [..]), ('array', n, t),
    ('vector', n, t), ('named', name)."""
    while s[i] == " ":
        i += 1
    if s[i] == "{":
        i += 1
        elems = []
        while True:
            while s[i] == " ":
                i += 1
            if s[i] == "}":
                return ("struct", elems), i + 1
            t, i = parse_type(s, i)
            elems.append(t)
            while s[i] == " ":
                i += 1
            if s[i] == ",":
                i += 1
    if s[i] in "[<":
        close = "]" if s[i] == "[" else ">"
        m = re.match(r"[\[<](\d+) x ", s[i:])
        i += m.end()
        t, i = parse_type(s, i)
        while s[i] == " ":
            i += 1
        assert s[i] == close
        return ("array" if close == "]" else "vector", int(m.group(1)), t), i + 1
    m = re.match(r"%[\w.$\"()]+|i\d+|float|double|ptr|void|half", s[i:])
    tok = m.group(0)
    if tok.startswith("%"):
        return ("named", tok), i + len(tok)
    return tok, i + len(tok)


def flatten(t, types):
    if isinstance(t, str):
        return [t]
    if t[0] == "named":
        return flatten(types[t[1]], types)
    if t[0] == "struct":
        return [x for e in t[1] for x in flatten(e, types)]
    if t[0] in ("array", "vector"):
        return flatten(t[2], types) * t[1]
    raise ValueError(t)


def show(t, types):
    if isinstance(t, str):
        return t
    if t[0] in ("named", "struct"):  # by scalar contents: clang's %struct.X and a literal struct compare equal
        return "{" + ", ".join(flatten(t, types)) + "}"
    if t[0] == "array":
        return f"[{t[1]} x {show(t[2], types)}]"
    return f"<{t[1]} x {show(t[2], types)}>"


def norm_part(part, types):
    """One parameter (or the result with its attributes) -> normalized string."""
    t, i = parse_type(part)
    rest = part[i:]
    attrs = []
    for a in ("byval", "sret"):
        if re.search(r"\b" + a + r"\(", rest):
            attrs.append(a)
    for a in ("zeroext", "signext"):
        if re.search(r"\b" + a + r"\b", rest):
            attrs.append(a)
    m = re.search(r"\balign (\d+)", rest)
    if m and t == "ptr":
        attrs.append("align " + m.group(1))
    return " ".join([show(t, types)] + attrs)


def signatures(ir):
    types = {}
    for m in re.finditer(r"^(%[\w.$\"]+) = type (.*)$", ir, re.M):
        types[m.group(1)] = parse_type(m.group(2))[0]
    sigs = {}
    for m in re.finditer(r"^(?:declare|define)\s+(.*?)@([\w.]+)\((.*)\)[^)]*$", ir, re.M):
        head, name, params = m.group(1), m.group(2), m.group(3)
        # Result: drop linkage and attributes in front of the type.
        head = re.sub(r"\b(dso_local|internal|noundef|noalias|range\([^)]*\)|nonnull|local_unnamed_addr)\b", "", head)
        ret_ext = [a for a in ("zeroext", "signext") if re.search(r"\b" + a + r"\b", head)]
        head = re.sub(r"\b(zeroext|signext)\b", "", head).strip()
        ret = norm_part(head, types) + "".join(" " + a for a in ret_ext)
        # Parameters: the attribute order differs; put the type first.
        ps = []
        for p in split_top(params):
            p = re.sub(r"%\d+$", "", p).strip()
            ps.append("..." if p == "..." else norm_part(p, types))
        sigs[name] = ret + " (" + ", ".join(ps) + ")"
    return sigs


# ---- the POSIX module against the C headers

POSIX_HEADERS = ["fcntl.h", "unistd.h", "sys/types.h", "sys/stat.h", "sys/time.h", "sys/uio.h", "sys/wait.h",
                 "sys/utsname.h", "time.h", "errno.h", "signal.h", "dirent.h", "poll.h", "stdlib.h", "string.h",
                 "sched.h", "dlfcn.h"]
POSIX_C_STRUCT = {"stat_t": "struct stat"}  # Jai name -> C type (else `struct <name>`)


# The targets the POSIX module supports: ojay's CPU name, clang's target, the
# C library's sysroot (None: the host's), ojay's flags.
POSIX_TARGETS = [
    ("X64", "x86_64-pc-linux-gnu", None, []),
    ("ARM64", "aarch64-linux-gnu", "aarch64", ["--target", "aarch64-unknown-linux-gnu"]),
]


def posix_source(cpu):
    """POSIX.jai as seen on CPU `cpu`: each top-level `#if CPU == .X {` ...
    `} else {` ... `}` block replaced by the branch taken (dedented)."""
    with open(os.path.join(REPO, "src", "modules", "POSIX.jai")) as f:
        lines = f.read().split("\n")
    out, mode = [], None  # mode: None outside a block, else whether the current branch is taken
    for line in lines:
        m = re.match(r"^#if CPU == \.(\w+) \{$", line)
        if m:
            mode = m.group(1) == cpu
            continue
        if mode is not None and line == "} else {":
            mode = not mode
            continue
        if mode is not None and line == "}":
            mode = None
            continue
        if mode is None:
            out.append(line)
        elif mode:
            out.append(line[4:] if line.startswith("    ") else line)
    return "\n".join(out)


def posix_declarations(cpu):
    """(structs {name: [members]}, functions [names], constants [names]) of POSIX.jai on `cpu`."""
    src = posix_source(cpu)
    structs = {}
    for m in re.finditer(r"^(\w+) :: struct \{([^{}]*)\}", src, re.M):
        members = re.findall(r"^\s+(\w+)\s*:", re.sub(r"//.*", "", m.group(2)), re.M)
        if members:
            structs[m.group(1)] = members
    functions = re.findall(r"^(\w+)\s*::\s*\(.*#foreign libc;", src, re.M)
    constants = re.findall(r"^([A-Z_][A-Z0-9_]*)\s*::\s*-?(?:0x[0-9A-Fa-f]+|\d+);", src, re.M)
    return structs, functions, constants


def cross_sysroot(arch):
    """The sysroot of the <arch>-linux-gnu cross C library (its gcc's, else /usr/<arch>-linux-gnu)."""
    gcc = shutil.which(f"{arch}-linux-gnu-gcc")
    root = subprocess.run([gcc, "-print-sysroot"], capture_output=True, text=True).stdout.strip() if gcc else ""
    if not root or root == "/":
        root = f"/usr/{arch}-linux-gnu"
    return root if os.path.isdir(os.path.join(root, "include")) else None


def check_posix(build_dir, clang, tmp, verbose):
    """Returns the number of differences over the POSIX module's targets."""
    if sys.platform != "linux":
        print("POSIX module: not checked (needs a Linux host)")
        return None
    total = 0
    for cpu, triple, cross, ojay_flags in POSIX_TARGETS:
        flags = ["--target=" + triple]
        if cross:
            root = cross_sysroot(cross)
            if not root:
                print(f"POSIX module ({triple}): not checked (no {cross}-linux-gnu C library found)")
                continue
            flags.append("--sysroot=" + root)
        total += check_posix_target(build_dir, clang, tmp, verbose, cpu, triple, flags, ojay_flags)
    return total


def check_posix_target(build_dir, clang, tmp, verbose, cpu, triple, clang_flags, ojay_flags):
    structs, functions, constants = posix_declarations(cpu)
    # C: the layouts and constants (as an array of values in clang's IR) and the functions' declarations.
    keys, exprs = [], []
    for name, members in structs.items():
        ct = POSIX_C_STRUCT.get(name, "struct " + name)
        keys.append(f"struct {name}")
        exprs.append(f"sizeof({ct})")
        for m in members:
            keys.append(f"member {name}.{m}")
            exprs.append(f"offsetof({ct}, {m})")
            keys.append(f"size {name}.{m}")
            exprs.append(f"sizeof((({ct} *)0)->{m})")
    for k in constants:
        keys.append(f"const {k}")
        exprs.append(f"(long long)({k})")
    c = ["#define _GNU_SOURCE"] + [f"#include <{h}>" for h in POSIX_HEADERS] + ["#include <stdio.h>", "#include <stddef.h>"]
    c.append("void *refs[] = {" + ", ".join(f"(void *)&{fn}" for fn in functions) + "};")
    c.append("long long layout_values[] = {" + ", ".join(exprs) + "};")
    c_path = os.path.join(tmp, f"posix_layout_{cpu}.c")
    with open(c_path, "w") as f:
        f.write("\n".join(c) + "\n")
    r = subprocess.run([clang] + clang_flags + ["-O0", "-w", "-S", "-emit-llvm", "-o", "-", c_path],
                       capture_output=True, text=True)
    if r.returncode:
        print(r.stderr)
        return 1
    m = re.search(r"^@layout_values = .*?\[\d+ x i64\] \[(.*)\]", r.stdout, re.M)
    values = re.findall(r"i64 (-?\d+)", m.group(1)) if m else []
    if len(values) != len(keys):
        print(f"POSIX module ({triple}): could not read the layout values from clang's IR")
        return 1
    want = {}
    for key, v in zip(keys, values):
        kind, name = key.split(" ", 1)
        if kind == "size":
            want["member " + name] = want["member " + name] + " " + v
        else:
            want[key] = v
    want_layout = [f"{k} {v}" for k, v in want.items()]
    want_sigs = signatures("\n".join(l for l in r.stdout.splitlines()
                                     if l.startswith("declare") or re.match(r"^%\S+ = type ", l)))
    # Jai: the same, from the module's type information at compile time, and its declarations.
    jai = ['#import "Basic";', '#import "POSIX";',
           "show :: (T: Type, name: string) {",
           "    info := cast(*Type_Info_Struct) T;",
           '    print("struct % %\\n", name, info.runtime_size);',
           '    for info.members  print("member %.% % %\\n", name, it.name, it.offset_in_bytes, it.type.runtime_size);',
           "}", "#run {"]
    jai += [f'    show({name}, "{name}");' for name in structs]
    jai += [f'    print("const {k} %\\n", {k});' for k in constants]
    jai += ["}", "main :: () {"] + [f"    ref_{i} := {fn};" for i, fn in enumerate(functions)] + ["}"]
    jai_path = os.path.join(tmp, f"posix_layout_{cpu}.jai")
    with open(jai_path, "w") as f:
        f.write("\n".join(jai) + "\n")
    ir_path = os.path.join(tmp, f"posix_layout_{cpu}.ll")
    r = subprocess.run([os.path.join(build_dir, "bin", "ojay-x86_64")] + ojay_flags + ["--emit-llvm", "-o", ir_path,
                                                                                       jai_path],
                       capture_output=True, text=True)
    if r.returncode:
        print(r.stderr)
        return 1
    got_layout = r.stdout.splitlines()
    with open(ir_path) as f:
        got_sigs = signatures(f.read())
    failures = 0
    want, got = set(want_layout), set(got_layout)
    for line in sorted(want - got):
        failures += 1
        key = " ".join(line.split()[:2])
        mine = [g for g in got_layout if g.startswith(key + " ")]
        print(f"MISMATCH [POSIX {triple}] C headers: {line}\n   POSIX.jai: {mine[0] if mine else '(missing)'}")
    for line in sorted(got - want):
        key = " ".join(line.split()[:2])
        if not any(w.startswith(key + " ") for w in want_layout):
            failures += 1
            print(f"MISMATCH [POSIX {triple}] POSIX.jai: {line}\n   C headers: (missing)")
    for fn in functions:
        g, w = got_sigs.get(fn), want_sigs.get(fn)
        if g != w:
            failures += 1
            print(f"MISMATCH [POSIX {triple}] {fn}\n   ojay:  {g}\n   clang: {w}")
        elif verbose:
            print(f"ok [POSIX {triple}] {fn}: {g}")
    print(f"POSIX module ({triple}): {len(functions)} functions, {len(structs)} structs and {len(constants)} "
          f"constants ({len(want_layout) + len(functions)} checks), {failures} differ from the C headers")
    return failures


# ---- shipped Linux graphics/multimedia modules (modules/) against installed C headers

def _pkg_cflags(pkg):
    try:
        return subprocess.check_output(["pkg-config", "--cflags", pkg], text=True, stderr=subprocess.DEVNULL).split()
    except (OSError, subprocess.CalledProcessError):
        return []


def _extract_foreign_funcs(paths):
    """Returns [(jai_name, c_name), ...] for every top-level `#foreign` decl in `paths`."""
    out = []
    seen = set()
    for p in paths:
        with open(p) as f:
            src = f.read()
        for m in re.finditer(r'^(\w+)\s*::\s*\([^\n]*#foreign\s+\w+(?:\s+"([^"]+)")?;', src, re.M):
            jname, cname = m.group(1), m.group(2) or m.group(1)
            if jname not in seen:
                seen.add(jname)
                out.append((jname, cname))
    return out


# Each entry: (module_name, probe_header, extra_includes, pkg, cflags, binding_files,
#              structs [(jai_name, c_type, [members])], constants [names])
GRAPHICS_MODULES = [
    ("SDL3", "/usr/include/SDL3/SDL.h",
     ["#include <SDL3/SDL.h>", "#include <SDL3/SDL_vulkan.h>"],
     "sdl3", ["-D_GNU_SOURCE"], ["SDL3/bindings.jai"],
     [
         ("SDL_Rect", "SDL_Rect", ["x", "y", "w", "h"]),
         ("SDL_FRect", "SDL_FRect", ["x", "y", "w", "h"]),
         ("SDL_Color", "SDL_Color", ["r", "g", "b", "a"]),
         ("SDL_FColor", "SDL_FColor", ["r", "g", "b", "a"]),
         ("SDL_AudioSpec", "SDL_AudioSpec", ["format", "channels", "freq"]),
         ("SDL_Surface", "SDL_Surface", ["flags", "format", "w", "h", "pitch", "pixels"]),
         ("SDL_Vertex", "SDL_Vertex", ["position", "color", "tex_coord"]),
         ("SDL_DisplayMode", "SDL_DisplayMode", ["displayID", "format", "w", "h", "pixel_density", "refresh_rate"]),
         ("SDL_KeyboardEvent", "SDL_KeyboardEvent", ["type", "timestamp", "windowID", "which", "scancode", "key", "mod", "down", "repeat"]),
         ("SDL_MouseButtonEvent", "SDL_MouseButtonEvent", ["type", "timestamp", "windowID", "button", "down", "clicks", "x", "y"]),
         ("SDL_Event", "SDL_Event", []),
     ],
     ["SDL_INIT_VIDEO", "SDL_INIT_AUDIO", "SDL_WINDOW_OPENGL", "SDL_WINDOW_VULKAN", "SDL_WINDOW_RESIZABLE",
      "SDL_EVENT_QUIT", "SDL_EVENT_KEY_DOWN", "SDLK_ESCAPE"]),
    ("EGL", "/usr/include/EGL/egl.h",
     ["#include <EGL/egl.h>"],
     None, [], ["EGL/bindings.jai"],
     [],
     ["EGL_OPENGL_API", "EGL_OPENGL_ES_API", "EGL_PBUFFER_BIT", "EGL_NONE", "EGL_SURFACE_TYPE",
      "EGL_RENDERABLE_TYPE", "EGL_CONTEXT_MAJOR_VERSION", "EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT"]),
    ("Vulkan", "/usr/include/vulkan/vulkan.h",
     ["#include <vulkan/vulkan.h>"],
     None, ["-DVK_USE_PLATFORM_WAYLAND_KHR", "-DVK_USE_PLATFORM_XLIB_KHR", "-DVK_USE_PLATFORM_XCB_KHR"],
     ["Vulkan/functions.jai"],
     [
         ("VkApplicationInfo", "VkApplicationInfo", ["sType", "pNext", "pApplicationName", "applicationVersion", "pEngineName", "engineVersion", "apiVersion"]),
         ("VkInstanceCreateInfo", "VkInstanceCreateInfo", ["sType", "pNext", "flags", "pApplicationInfo", "enabledLayerCount", "ppEnabledLayerNames", "enabledExtensionCount", "ppEnabledExtensionNames"]),
         ("VkPhysicalDeviceProperties", "VkPhysicalDeviceProperties", ["apiVersion", "driverVersion", "vendorID", "deviceID", "deviceType", "deviceName", "pipelineCacheUUID", "limits", "sparseProperties"]),
         ("VkPhysicalDeviceMemoryProperties", "VkPhysicalDeviceMemoryProperties", ["memoryTypeCount", "memoryTypes", "memoryHeapCount", "memoryHeaps"]),
         ("VkDeviceCreateInfo", "VkDeviceCreateInfo", ["sType", "pNext", "flags", "queueCreateInfoCount", "pQueueCreateInfos", "enabledExtensionCount", "ppEnabledExtensionNames", "pEnabledFeatures"]),
         ("VkSwapchainCreateInfoKHR", "VkSwapchainCreateInfoKHR", ["sType", "surface", "minImageCount", "imageFormat", "imageColorSpace", "imageExtent", "imageArrayLayers", "imageUsage", "presentMode", "clipped"]),
         ("VkGraphicsPipelineCreateInfo", "VkGraphicsPipelineCreateInfo", ["sType", "stageCount", "pStages", "pVertexInputState", "layout", "renderPass", "subpass"]),
         ("VkSubmitInfo", "VkSubmitInfo", ["sType", "waitSemaphoreCount", "commandBufferCount", "signalSemaphoreCount"]),
         ("VkWaylandSurfaceCreateInfoKHR", "VkWaylandSurfaceCreateInfoKHR", ["sType", "display", "surface"]),
         ("VkXlibSurfaceCreateInfoKHR", "VkXlibSurfaceCreateInfoKHR", ["sType", "dpy", "window"]),
         ("VkXcbSurfaceCreateInfoKHR", "VkXcbSurfaceCreateInfoKHR", ["sType", "connection", "window"]),
     ],
     ["VK_SUCCESS", "VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO", "VK_QUEUE_GRAPHICS_BIT", "VK_FORMAT_B8G8R8A8_SRGB"]),
    ("Wayland", "/usr/include/wayland-client.h",
     ["#include <wayland-client.h>"],
     None, [], ["Wayland/bindings.jai"],
     [
         ("wl_interface", "struct wl_interface", ["name", "version", "method_count", "methods", "event_count", "events"]),
         ("wl_message", "struct wl_message", ["name", "signature", "types"]),
         ("wl_list", "struct wl_list", ["prev", "next"]),
         ("wl_array", "struct wl_array", ["size", "alloc", "data"]),
         ("wl_argument", "union wl_argument", []),
     ],
     ["WL_MARSHAL_FLAG_DESTROY"]),
    ("X11", "/usr/include/X11/Xlib.h",
     ["#include <X11/Xlib.h>", "#include <X11/Xutil.h>", "#include <X11/keysym.h>"],
     None, [], ["X11/bindings.jai"],
     [
         ("XKeyEvent", "XKeyEvent", ["type", "serial", "send_event", "display", "window", "root", "subwindow", "time", "x", "y", "state", "keycode"]),
         ("XButtonEvent", "XButtonEvent", ["type", "display", "window", "x", "y", "state", "button"]),
         ("XConfigureEvent", "XConfigureEvent", ["type", "display", "event", "window", "x", "y", "width", "height"]),
         ("XWindowAttributes", "XWindowAttributes", ["x", "y", "width", "height", "depth", "visual", "root", "map_state"]),
         ("XSetWindowAttributes", "XSetWindowAttributes", ["background_pixel", "border_pixel", "event_mask", "colormap"]),
         ("XSizeHints", "XSizeHints", ["flags", "x", "y", "width", "height", "min_width", "min_height"]),
         ("XVisualInfo", "XVisualInfo", ["visual", "visualid", "screen", "depth", "bits_per_rgb"]),
         ("XImage", "XImage", ["width", "height", "format", "data", "byte_order", "bitmap_unit", "depth", "bytes_per_line", "bits_per_pixel"]),
         ("XEvent", "XEvent", []),
     ],
     ["KeyPress", "KeyRelease", "ButtonPress", "Expose", "StructureNotifyMask", "ExposureMask", "KeyPressMask", "XK_Escape"]),
    ("FreeType", "/usr/include/freetype2/ft2build.h",
     ["#include <ft2build.h>", "#include FT_FREETYPE_H"],
     "freetype2", [], ["FreeType/bindings.jai"],
     [
         ("FT_Vector", "FT_Vector", ["x", "y"]),
         ("FT_BBox", "FT_BBox", ["xMin", "yMin", "xMax", "yMax"]),
         ("FT_Matrix", "FT_Matrix", [("xx_", "xx"), "xy", "yx", "yy"]),
         ("FT_Bitmap", "FT_Bitmap", ["rows", "width", "pitch", "buffer", "num_grays", "pixel_mode"]),
         ("FT_Glyph_Metrics", "FT_Glyph_Metrics", ["width", "height", "horiBearingX", "horiBearingY", "horiAdvance"]),
         ("FT_Size_Metrics", "FT_Size_Metrics", ["x_ppem", "y_ppem", "x_scale", "y_scale", "ascender", "descender", "height"]),
         ("FT_GlyphSlotRec", "FT_GlyphSlotRec", ["library", "face", "metrics", "advance", "format", "bitmap", "bitmap_left", "bitmap_top"]),
         ("FT_FaceRec", "FT_FaceRec", ["num_faces", "face_index", "face_flags", "num_glyphs", "family_name", "style_name", "glyph", "size"]),
     ],
     ["FT_LOAD_DEFAULT", "FT_LOAD_RENDER", "FT_RENDER_MODE_NORMAL", "FT_PIXEL_MODE_GRAY"]),
    ("GL", "/usr/include/GL/glcorearb.h",
     ["#include <GL/glcorearb.h>"],
     None, ["-DGL_GLEXT_PROTOTYPES"], [],
     [],
     ["GL_COLOR_BUFFER_BIT", "GL_DEPTH_BUFFER_BIT", "GL_TRIANGLES", "GL_FLOAT", "GL_UNSIGNED_BYTE",
      "GL_RGBA", "GL_VERSION", "GL_VERTEX_SHADER", "GL_FRAGMENT_SHADER", "GL_ARRAY_BUFFER",
      "GL_STATIC_DRAW", "GL_TRUE", "GL_FALSE", "GL_NO_ERROR"]),
    ("GLES3", "/usr/include/GLES3/gl32.h",
     ["#include <GLES3/gl32.h>"],
     None, ["-DGL_GLEXT_PROTOTYPES"], [],
     [],
     ["GL_COLOR_BUFFER_BIT", "GL_TRIANGLES", "GL_FLOAT", "GL_RGBA", "GL_VERSION",
      "GL_VERTEX_SHADER", "GL_FRAGMENT_SHADER", "GL_ARRAY_BUFFER", "GL_STATIC_DRAW", "GL_NO_ERROR"]),
]


def check_graphics_modules(build_dir, clang, tmp, verbose):
    """Checks the shipped Linux modules in modules/ against installed C headers."""
    if sys.platform != "linux":
        print("Linux modules: not checked (needs a Linux host)")
        return 0
    mod_root = os.path.join(REPO, "modules")
    ojay = os.path.join(build_dir, "bin", "ojay-x86_64")
    total_failures = 0
    for mod, probe, includes, pkg, base_cflags, binding_files, structs, constants in GRAPHICS_MODULES:
        cflags = list(base_cflags)
        if pkg:
            cflags += _pkg_cflags(pkg)
        if not os.path.isfile(probe) and not any(
            os.path.isfile(os.path.join(f[2:], os.path.basename(probe))) for f in cflags if f.startswith("-I")
        ):
            print(f"{mod} module: not checked (headers not installed)")
            continue
        funcs = _extract_foreign_funcs([os.path.join(mod_root, bf) for bf in binding_files])

        keys, exprs = [], []
        for jname, ctype, members in structs:
            keys.append(f"struct {jname}")
            exprs.append(f"(long long)sizeof({ctype})")
            for m in members:
                jm, cm = m if isinstance(m, tuple) else (m, m)
                keys.append(f"member {jname}.{jm}")
                exprs.append(f"(long long)offsetof({ctype}, {cm})")
                keys.append(f"size {jname}.{jm}")
                exprs.append(f"(long long)sizeof((({ctype} *)0)->{cm})")
        for k in constants:
            keys.append(f"const {k}")
            exprs.append(f"(long long)({k})")

        c = list(includes) + ["#include <stddef.h>", "#include <stdint.h>"]
        if exprs:
            c.append("long long layout_values[] = {" + ", ".join(exprs) + "};")
        if funcs:
            # Undefine C convenience macros (e.g. `#define SDL_memcpy memcpy`) so `&fn`
            # checks the real exported symbol declared in the header.
            c += [f"#undef {cname}" for _, cname in funcs]
            c.append("void *refs[] = {" + ", ".join(f"(void *)&{cname}" for _, cname in funcs) + "};")
        c_path = os.path.join(tmp, f"gfx_{mod}.c")
        with open(c_path, "w") as f:
            f.write("\n".join(c) + "\n")
        r = subprocess.run([clang, "--target=x86_64-pc-linux-gnu"] + cflags + ["-O0", "-w", "-S", "-emit-llvm", "-o", "-", c_path],
                           capture_output=True, text=True)
        if r.returncode:
            print(f"{mod} module: clang failed:\n{r.stderr}")
            total_failures += 1
            continue
        want_layout = []
        if exprs:
            m = re.search(r"^@layout_values = .*?\[\d+ x i64\] \[(.*)\]", r.stdout, re.M)
            values = re.findall(r"i64 (-?\d+)", m.group(1)) if m else []
            if len(values) != len(keys):
                print(f"{mod} module: could not read layout values from clang's IR")
                total_failures += 1
                continue
            want = {}
            for key, v in zip(keys, values):
                kind, name = key.split(" ", 1)
                if kind == "size":
                    want["member " + name] = want["member " + name] + " " + v
                else:
                    want[key] = v
            want_layout = [f"{k} {v}" for k, v in want.items()]
        want_sigs = signatures("\n".join(l for l in r.stdout.splitlines()
                                         if l.startswith("declare") or re.match(r"^%\S+ = type ", l)))

        jai = ['#import "Basic";', f'#import "{mod}";',
               "show_size :: (T: Type, name: string) {",
               "    info := cast(*Type_Info_Struct) T;",
               '    print("struct % %\\n", name, info.runtime_size);',
               "}",
               "show_member :: (T: Type, name: string, field: string) {",
               "    info := cast(*Type_Info_Struct) T;",
               "    for info.members {",
               "        if it.name == field {",
               '            print("member %.% % %\\n", name, field, it.offset_in_bytes, it.type.runtime_size);',
               "            return;",
               "        }",
               "    }",
               "}", "#run {"]
        for jname, _, members in structs:
            jai.append(f'    show_size({jname}, "{jname}");')
            for mem in members:
                jm = mem[0] if isinstance(mem, tuple) else mem
                jai.append(f'    show_member({jname}, "{jname}", "{jm}");')
        for k in constants:
            jai.append(f'    print("const {k} %\\n", cast(s64) {k});')
        jai += ["}", "main :: () {"]
        for i, (jname, _) in enumerate(funcs):
            jai.append(f"    ref_{i} := {jname};")
        jai.append("}")
        jai_path = os.path.join(tmp, f"gfx_{mod}.jai")
        ir_path = os.path.join(tmp, f"gfx_{mod}.ll")
        with open(jai_path, "w") as f:
            f.write("\n".join(jai) + "\n")
        r = subprocess.run([ojay, "--emit-llvm", "-o", ir_path, jai_path], capture_output=True, text=True)
        if r.returncode:
            print(f"{mod} module: ojay failed:\n{r.stderr}")
            total_failures += 1
            continue
        got_layout = r.stdout.splitlines()
        with open(ir_path) as f:
            got_sigs = signatures(f.read())

        failures = 0
        want_s, got_s = set(want_layout), set(got_layout)
        for line in sorted(want_s - got_s):
            failures += 1
            key = " ".join(line.split()[:2])
            mine = [g for g in got_layout if g.startswith(key + " ")]
            print(f"MISMATCH [{mod}] C headers: {line}\n   {mod}: {mine[0] if mine else '(missing)'}")
        for jname, cname in funcs:
            g, w = got_sigs.get(cname), want_sigs.get(cname)
            if g != w:
                failures += 1
                print(f"MISMATCH [{mod}] {jname} ({cname})\n   ojay:  {g}\n   clang: {w}")
            elif verbose:
                print(f"ok [{mod}] {jname}: {g}")
        print(f"{mod} module: {len(funcs)} functions, {len(structs)} structs and {len(constants)} constants "
              f"({len(want_layout) + len(funcs)} checks), {failures} differ from the C headers")
        total_failures += failures
    return total_failures


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--build-dir", default=os.path.join(REPO, "build"))
    ap.add_argument("-v", "--verbose", action="store_true")
    args = ap.parse_args()
    clang = shutil.which("clang")
    if not clang:
        print("clang not found")
        return 2
    c_src, jai_src, names = sources()
    tmp = tempfile.mkdtemp(prefix="ojay-abi-")
    with open(os.path.join(tmp, "abi.c"), "w") as f:
        f.write(c_src)
    with open(os.path.join(tmp, "abi.jai"), "w") as f:
        f.write(jai_src)
    failures = checked = 0
    for target, (compiler, cflags, *ojay_flags) in TARGETS.items():
        ojay_flags = ojay_flags[0] if ojay_flags else []
        r = subprocess.run([clang] + cflags + ["-O0", "-S", "-emit-llvm", "-o", "-", os.path.join(tmp, "abi.c")],
                           capture_output=True, text=True)
        if r.returncode:
            print(r.stderr)
            return 2
        want = signatures(r.stdout)
        r = subprocess.run([os.path.join(args.build_dir, "bin", compiler)] + ojay_flags + ["--emit-llvm", "-o", "-",
                            os.path.join(tmp, "abi.jai")], capture_output=True, text=True)
        if r.returncode:
            print(r.stderr)
            return 2
        got = signatures(r.stdout)
        pairs = [(f"f_{n}", f"f_{n}") for n in names] + [(f"g_{n}", f"f_{n}") for n in names]
        pairs += [(jp.split(" ")[0], jp.split(" ")[0]) for _, jp in EXTRA]
        for mine, ref in pairs:
            checked += 1
            g, w = got.get(mine), want.get(ref)
            if g != w:
                failures += 1
                print(f"MISMATCH [{target}] {mine}\n   ojay:  {g}\n   clang: {w}")
            elif args.verbose:
                print(f"ok [{target}] {mine}: {g}")
    print(f"{checked - failures} signatures match clang, {failures} differ")

    # The runtime libraries' entry points.
    with open(os.path.join(tmp, "runtime_user.jai"), "w") as f:
        f.write(RUNTIME_USER)
    # Under an RTOS there is no File module (no semihosting).
    with open(os.path.join(tmp, "runtime_user_rtos.jai"), "w") as f:
        f.write(RUNTIME_USER.replace('#import "File";\n', "").replace('    ok := file_exists("x");\n', ""))
    rt_src = os.path.join(REPO, "runtime", "ojay_runtime.c")
    # The RTOS glue's functions (the Thread module calls them too), from its header.
    glue_h = os.path.join(REPO, "runtime", "rtos", "ojay_rtos.h")
    with open(glue_h) as f:
        glue_names = sorted(set(re.findall(r"\b(__ojay_rtos_\w+)\(", f.read())))
    glue_c = os.path.join(tmp, "rtos_glue.c")
    with open(glue_c, "w") as f:
        f.write(f'#include "{glue_h}"\nvoid *const glue[] = {{ {", ".join("(void *)" + n for n in glue_names)} }};\n')
    rt_failures = rt_checked = 0
    for lib, target, cflags, *rtos in RUNTIMES:
        compiler, _, *ojay_flags = TARGETS[target]
        ojay_flags = (ojay_flags[0] if ojay_flags else []) + (rtos[0] if rtos else [])
        ir = ""
        for src in [rt_src] + ([glue_c] if rtos else []):
            r = subprocess.run([clang] + cflags + RT_COMMON + ["-S", "-emit-llvm", "-o", "-", src],
                               capture_output=True, text=True)
            if r.returncode:
                print(r.stderr)
                return 2
            # (Only the runtime's entry points, and the glue's: other functions have heads the
            # parser does not take.)
            ir += "\n".join(l for l in r.stdout.splitlines()
                            if re.match(r"^define\b[^@]*@__ojay", l) or re.match(r"^%\S+ = type ", l)
                            or (src == glue_c and re.match(r"^declare\b[^@]*@__ojay_rtos_", l))) + "\n"
        defined = signatures(ir)
        user = "runtime_user_rtos.jai" if rtos else "runtime_user.jai"
        r = subprocess.run([os.path.join(args.build_dir, "bin", compiler)] + ojay_flags +
                           ["--emit-llvm", "-o", "-", os.path.join(tmp, user)],
                           capture_output=True, text=True)
        if r.returncode:
            print(r.stderr)
            return 2
        declared = re.findall(r"^declare\s.*?@(__ojay\w*)\(", r.stdout, re.M)
        used = signatures(r.stdout)
        for name in declared:
            rt_checked += 1
            g, w = used.get(name), defined.get(name)
            if w is None:
                rt_failures += 1
                print(f"MISSING [{lib}] {name}: declared by the program, not defined by the runtime")
            elif g != w:
                rt_failures += 1
                print(f"MISMATCH [{lib}] {name}\n   program: {g}\n   runtime: {w}")
            elif args.verbose:
                print(f"ok [{lib}] {name}: {g}")
    print(f"{rt_checked - rt_failures} runtime entry points match the runtime libraries, {rt_failures} differ")
    posix_failures = check_posix(args.build_dir, clang, tmp, args.verbose) or 0
    gfx_failures = check_graphics_modules(args.build_dir, clang, tmp, args.verbose) or 0
    shutil.rmtree(tmp, ignore_errors=True)
    return 1 if failures or rt_failures or posix_failures or gfx_failures else 0


if __name__ == "__main__":
    sys.exit(main())
