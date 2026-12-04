#!/usr/bin/env python3
"""Generates Jai bindings for C libraries from their C headers using libclang.

    tools/c2jai.py [options] <header>... [-- <clang flags>...]

Examples:
    tools/c2jai.py /usr/include/SDL3/SDL.h --lib libSDL3 \\
        --include '/SDL3/' -o modules/SDL3/bindings.jai -- -D_GNU_SOURCE
    tools/c2jai.py /usr/include/GL/glcorearb.h --proc-struct GL_Procedures \\
        --proc-using gl --include '/GL/glcorearb\\.h$' -o modules/GL/bindings.jai \\
        -- -DGL_GLEXT_PROTOTYPES

Features:
  * Real C parsing and target layout via libclang (clang.cindex).
  * Translates typedefs, structs, unions, anonymous nested structs/unions,
    opaque forward declarations, bitfield structs (packed to exact clang size
    and alignment), flexible array members, enums (with exact C underlying
    types), #foreign functions (including C varargs), #elsewhere extern
    globals, dynamic procedure tables (--proc-struct), and #define constants
    (integers, hex, floats, strings, pointer casts, and computed macro
    expressions expanded through clang -E).
  * Emits #assert size_of(T) == N; for every complete struct/union so layout
    agreement with C is checked at compile time.
"""

import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile

try:
    import clang.cindex as ci
except ImportError as exc:
    sys.stderr.write(
        "c2jai: Python clang bindings (clang.cindex) are required: %s\n" % exc
    )
    sys.exit(2)


JAI_RESERVED = set(
    """
    if else then ifx case while for break continue return defer
    struct union enum enum_flags using cast xx
    true false null inline remove it it_index
    int float float32 float64 bool string void Type Any Code
    u8 u16 u32 u64 s8 s16 s32 s64
    context operator push_context size_of type_of type_info
    is_constant initializer_of
    """.split()
)

INT64_MAX = (1 << 63) - 1
UINT64_MAX = (1 << 64) - 1

# Standard C integer/scalar typedef names mapped directly to Jai primitives
# rather than pulling in glibc internal typedefs.
STD_TYPEDEFS = {
    "int8_t": "s8",
    "int16_t": "s16",
    "int32_t": "s32",
    "int64_t": "s64",
    "uint8_t": "u8",
    "uint16_t": "u16",
    "uint32_t": "u32",
    "uint64_t": "u64",
    "intptr_t": "s64",
    "uintptr_t": "u64",
    "ptrdiff_t": "s64",
    "size_t": "u64",
    "ssize_t": "s64",
    "wchar_t": "s32",
    "intmax_t": "s64",
    "uintmax_t": "u64",
    "int_least8_t": "s8",
    "int_least16_t": "s16",
    "int_least32_t": "s32",
    "int_least64_t": "s64",
    "uint_least8_t": "u8",
    "uint_least16_t": "u16",
    "uint_least32_t": "u32",
    "uint_least64_t": "u64",
    "int_fast8_t": "s8",
    "int_fast16_t": "s64",
    "int_fast32_t": "s64",
    "int_fast64_t": "s64",
    "uint_fast8_t": "u8",
    "uint_fast16_t": "u64",
    "uint_fast32_t": "u64",
    "uint_fast64_t": "u64",
    "bool": "bool",
    "_Bool": "bool",
}


def safe_ident(name, fallback="_arg"):
    s = re.sub(r"[^A-Za-z0-9_]", "_", (name or "").strip())
    if not s:
        return fallback
    if s[0].isdigit():
        s = "_" + s
    if s in JAI_RESERVED:
        s += "_"
    return s


def fmt_int(v, prefer_hex=False):
    if v < 0:
        return str(v)
    if prefer_hex or v >= 0x10000:
        h = "%X" % v
        if len(h) > 4:
            h = "_".join(
                h[max(0, i - 4) : i] for i in range(len(h), 0, -4)[::-1]
            )
        return "0x" + h
    return str(v)


def align_up(v, a):
    return (v + a - 1) // a * a if a > 1 else v


def is_pow2(n):
    return n > 0 and (n & (n - 1)) == 0


def clang_resource_dir(clang_exe):
    try:
        out = subprocess.check_output(
            [clang_exe, "-print-resource-dir"], text=True, stderr=subprocess.DEVNULL
        ).strip()
        return out if out and os.path.isdir(out) else None
    except (OSError, subprocess.CalledProcessError):
        return None


def jai_escape_string(s):
    out = []
    for ch in s:
        o = ord(ch)
        if ch == "\\":
            out.append("\\\\")
        elif ch == '"':
            out.append('\\"')
        elif ch == "\n":
            out.append("\\n")
        elif ch == "\r":
            out.append("\\r")
        elif ch == "\t":
            out.append("\\t")
        elif ch == "\0":
            out.append("\\0")
        elif 32 <= o < 127:
            out.append(ch)
        else:
            out.append("\\x%02X" % o)
    return '"' + "".join(out) + '"'


# ---------------------------------------------------------------------------
# C constant expression parser for expanded preprocessor macros.

_C_INT_TYPES = {
    "char": (8, True),
    "signed char": (8, True),
    "unsigned char": (8, False),
    "short": (16, True),
    "short int": (16, True),
    "signed short": (16, True),
    "signed short int": (16, True),
    "unsigned short": (16, False),
    "unsigned short int": (16, False),
    "int": (32, True),
    "signed": (32, True),
    "signed int": (32, True),
    "unsigned": (32, False),
    "unsigned int": (32, False),
    "long": (64, True),
    "long int": (64, True),
    "signed long": (64, True),
    "signed long int": (64, True),
    "unsigned long": (64, False),
    "unsigned long int": (64, False),
    "long long": (64, True),
    "long long int": (64, True),
    "signed long long": (64, True),
    "signed long long int": (64, True),
    "unsigned long long": (64, False),
    "unsigned long long int": (64, False),
    "int8_t": (8, True),
    "uint8_t": (8, False),
    "int16_t": (16, True),
    "uint16_t": (16, False),
    "int32_t": (32, True),
    "uint32_t": (32, False),
    "int64_t": (64, True),
    "uint64_t": (64, False),
    "size_t": (64, False),
    "ssize_t": (64, True),
    "intptr_t": (64, True),
    "uintptr_t": (64, False),
    "ptrdiff_t": (64, True),
    "Sint8": (8, True),
    "Uint8": (8, False),
    "Sint16": (16, True),
    "Uint16": (16, False),
    "Sint32": (32, True),
    "Uint32": (32, False),
    "Sint64": (64, True),
    "Uint64": (64, False),
    "GLenum": (32, False),
    "GLuint": (32, False),
    "GLint": (32, True),
    "GLuint64": (64, False),
    "GLint64": (64, True),
    "GLbitfield": (32, False),
    "EGLint": (32, True),
    "EGLenum": (32, False),
    "EGLTime": (64, False),
    "EGLTimeKHR": (64, False),
    "VkFlags": (32, False),
    "VkFlags64": (64, False),
    "FT_Long": (64, True),
    "FT_ULong": (64, False),
    "FT_Int": (32, True),
    "FT_UInt": (32, False),
    "FT_Int32": (32, True),
    "FT_UInt32": (32, False),
}

_C_FLOAT_TYPES = {"float", "double", "GLfloat", "GLdouble", "GLclampf", "GLclampd"}

_C_TOKEN_RE = re.compile(
    r"""
      (?P<ws>\s+)
    | (?P<str>"(?:\\.|[^"\\])*")
    | (?P<chr>'(?:\\.|[^'\\])+')
    | (?P<hex>0[xX][0-9A-Fa-f]+[uUlL]*)
    | (?P<bin>0[bB][01]+[uUlL]*)
    | (?P<flt>(?:\d+\.\d*|\.\d+)(?:[eE][+-]?\d+)?[fFlL]?|\d+[eE][+-]?\d+[fFlL]?)
    | (?P<dec>\d+[uUlL]*)
    | (?P<op><<|>>|<=|>=|==|!=|&&|\|\||[+\-*/%&|^~!?:(),])
    | (?P<id>[A-Za-z_][A-Za-z0-9_]*)
    | (?P<bad>.)
    """,
    re.VERBOSE,
)


class _ConstVal:
    """Evaluated C macro constant: kind in ('int', 'float', 'string', 'ptr')."""

    __slots__ = ("kind", "value", "hex_hint", "ptr_type")

    def __init__(self, kind, value, hex_hint=False, ptr_type="*void"):
        self.kind = kind
        self.value = value
        self.hex_hint = hex_hint
        self.ptr_type = ptr_type


def _cast_int(val, bits, signed):
    mask = (1 << bits) - 1
    u = int(val) & mask
    if signed and (u & (1 << (bits - 1))):
        return u - (1 << bits)
    return u


def _unescape_c_str(lit):
    # lit includes surrounding quotes
    s = lit[1:-1]
    out = []
    i = 0
    while i < len(s):
        if s[i] == "\\" and i + 1 < len(s):
            c = s[i + 1]
            if c == "n":
                out.append("\n")
                i += 2
            elif c == "r":
                out.append("\r")
                i += 2
            elif c == "t":
                out.append("\t")
                i += 2
            elif c == "\\":
                out.append("\\")
                i += 2
            elif c == '"':
                out.append('"')
                i += 2
            elif c == "'":
                out.append("'")
                i += 2
            elif c == "0":
                out.append("\0")
                i += 2
            elif c == "x" and i + 3 < len(s):
                try:
                    out.append(chr(int(s[i + 2 : i + 4], 16)))
                    i += 4
                except ValueError:
                    return None
            else:
                out.append(c)
                i += 2
        else:
            out.append(s[i])
            i += 1
    return "".join(out)


def eval_c_macro_expr(text, sym_ints, ptr_typedefs, int_typedefs):
    """Evaluates an already-preprocessed C constant expression.
    Returns _ConstVal or None if not a simple constant expression."""
    text = text.strip()
    if not text:
        return None
    tokens = []
    for m in _C_TOKEN_RE.finditer(text):
        k = m.lastgroup
        if k == "ws":
            continue
        if k == "bad":
            return None
        tokens.append((k, m.group(0)))
    if not tokens:
        return None

    # Fast path: adjacent string literals ("a" "b")
    if all(k == "str" for k, _ in tokens):
        parts = []
        for _, v in tokens:
            u = _unescape_c_str(v)
            if u is None:
                return None
            parts.append(u)
        return _ConstVal("string", "".join(parts))

    pos = [0]

    def peek(off=0):
        idx = pos[0] + off
        return tokens[idx] if idx < len(tokens) else ("eof", "")

    def consume():
        t = tokens[pos[0]]
        pos[0] += 1
        return t

    def try_parse_cast_type():
        """If at `( <type> )`, consumes it and returns ('int', bits, signed) | ('float',) | ('ptr', jai_type), else None."""
        if peek() != ("op", "("):
            return None
        save = pos[0]
        consume()  # (
        words = []
        stars = 0
        while True:
            k, v = peek()
            if k == "id":
                if v in ("const", "volatile", "restrict", "struct", "enum"):
                    consume()
                    continue
                words.append(v)
                consume()
            elif (k, v) == ("op", "*"):
                stars += 1
                consume()
            elif (k, v) == ("op", ")"):
                consume()
                break
            else:
                pos[0] = save
                return None
        if not words:
            pos[0] = save
            return None
        tname = " ".join(words)
        if stars > 0:
            if tname == "void" and stars == 1:
                return ("ptr", "*void")
            return ("ptr", "*void")
        if tname in ptr_typedefs:
            return ("ptr", ptr_typedefs[tname])
        if tname in int_typedefs:
            bits, sgn = int_typedefs[tname]
            return ("int", bits, sgn)
        if tname in _C_INT_TYPES:
            bits, sgn = _C_INT_TYPES[tname]
            return ("int", bits, sgn)
        if tname in _C_FLOAT_TYPES:
            return ("float",)
        pos[0] = save
        return None

    def parse_ternary():
        v = parse_lor()
        if v is None:
            return None
        if peek() == ("op", "?"):
            consume()
            t = parse_ternary()
            if t is None or peek() != ("op", ":"):
                return None
            consume()
            f = parse_ternary()
            if f is None:
                return None
            return t if v.value else f
        return v

    def parse_bin(next_fn, ops):
        lhs = next_fn()
        if lhs is None:
            return None
        while peek()[0] == "op" and peek()[1] in ops:
            op = consume()[1]
            rhs = next_fn()
            if rhs is None or lhs.kind not in ("int", "float") or rhs.kind not in ("int", "float"):
                return None
            hh = lhs.hex_hint or rhs.hex_hint
            if lhs.kind == "float" or rhs.kind == "float":
                a, b = float(lhs.value), float(rhs.value)
                if op == "+":
                    lhs = _ConstVal("float", a + b)
                elif op == "-":
                    lhs = _ConstVal("float", a - b)
                elif op == "*":
                    lhs = _ConstVal("float", a * b)
                elif op == "/":
                    if b == 0:
                        return None
                    lhs = _ConstVal("float", a / b)
                elif op == "==":
                    lhs = _ConstVal("int", int(a == b))
                elif op == "!=":
                    lhs = _ConstVal("int", int(a != b))
                elif op == "<":
                    lhs = _ConstVal("int", int(a < b))
                elif op == "<=":
                    lhs = _ConstVal("int", int(a <= b))
                elif op == ">":
                    lhs = _ConstVal("int", int(a > b))
                elif op == ">=":
                    lhs = _ConstVal("int", int(a >= b))
                else:
                    return None
            else:
                a, b = int(lhs.value), int(rhs.value)
                if op == "+":
                    lhs = _ConstVal("int", a + b, hh)
                elif op == "-":
                    lhs = _ConstVal("int", a - b, hh)
                elif op == "*":
                    lhs = _ConstVal("int", a * b, hh)
                elif op == "/":
                    if b == 0:
                        return None
                    # C truncates toward zero
                    lhs = _ConstVal("int", int(a / b) if (a < 0) ^ (b < 0) else a // b, hh)
                elif op == "%":
                    if b == 0:
                        return None
                    q = int(a / b) if (a < 0) ^ (b < 0) else a // b
                    lhs = _ConstVal("int", a - q * b, hh)
                elif op == "<<":
                    if b < 0 or b > 128:
                        return None
                    lhs = _ConstVal("int", a << b, True)
                elif op == ">>":
                    if b < 0 or b > 128:
                        return None
                    lhs = _ConstVal("int", a >> b, hh)
                elif op == "&":
                    lhs = _ConstVal("int", a & b, True)
                elif op == "|":
                    lhs = _ConstVal("int", a | b, True)
                elif op == "^":
                    lhs = _ConstVal("int", a ^ b, True)
                elif op == "==":
                    lhs = _ConstVal("int", int(a == b))
                elif op == "!=":
                    lhs = _ConstVal("int", int(a != b))
                elif op == "<":
                    lhs = _ConstVal("int", int(a < b))
                elif op == "<=":
                    lhs = _ConstVal("int", int(a <= b))
                elif op == ">":
                    lhs = _ConstVal("int", int(a > b))
                elif op == ">=":
                    lhs = _ConstVal("int", int(a >= b))
                elif op == "&&":
                    lhs = _ConstVal("int", int(bool(a) and bool(b)))
                elif op == "||":
                    lhs = _ConstVal("int", int(bool(a) or bool(b)))
                else:
                    return None
        return lhs

    def parse_lor():
        return parse_bin(parse_land, ("||",))

    def parse_land():
        return parse_bin(parse_bor, ("&&",))

    def parse_bor():
        return parse_bin(parse_bxor, ("|",))

    def parse_bxor():
        return parse_bin(parse_band, ("^",))

    def parse_band():
        return parse_bin(parse_eq, ("&",))

    def parse_eq():
        return parse_bin(parse_rel, ("==", "!="))

    def parse_rel():
        return parse_bin(parse_shift, ("<", "<=", ">", ">="))

    def parse_shift():
        return parse_bin(parse_add, ("<<", ">>"))

    def parse_add():
        return parse_bin(parse_mul, ("+", "-"))

    def parse_mul():
        return parse_bin(parse_unary, ("*", "/", "%"))

    def parse_unary():
        ct = try_parse_cast_type()
        if ct is not None:
            v = parse_unary()
            if v is None:
                return None
            if ct[0] == "ptr":
                if v.kind == "ptr":
                    return _ConstVal("ptr", v.value, True, ct[1])
                if v.kind != "int":
                    return None
                return _ConstVal("ptr", int(v.value) & UINT64_MAX, True, ct[1])
            if ct[0] == "float":
                if v.kind not in ("int", "float"):
                    return None
                return _ConstVal("float", float(v.value))
            _, bits, sgn = ct
            if v.kind not in ("int", "float"):
                return None
            return _ConstVal("int", _cast_int(v.value, bits, sgn), v.hex_hint)

        k, v = peek()
        if k == "op" and v in ("+", "-", "~", "!"):
            consume()
            op_val = parse_unary()
            if op_val is None or op_val.kind not in ("int", "float"):
                return None
            if v == "+":
                return op_val
            if v == "-":
                return _ConstVal(op_val.kind, -op_val.value, op_val.hex_hint)
            if v == "~":
                if op_val.kind != "int":
                    return None
                return _ConstVal("int", ~int(op_val.value), True)
            if v == "!":
                return _ConstVal("int", int(not op_val.value))
        return parse_primary()

    def parse_primary():
        k, v = peek()
        if (k, v) == ("op", "("):
            consume()
            inner = parse_ternary()
            if inner is None or peek() != ("op", ")"):
                return None
            consume()
            return inner
        if k == "hex":
            consume()
            raw = v.rstrip("uUlL")
            val = int(raw, 16)
            return _ConstVal("int", val, True)
        if k == "bin":
            consume()
            raw = v.rstrip("uUlL")
            return _ConstVal("int", int(raw, 2), True)
        if k == "dec":
            consume()
            raw = v.rstrip("uUlL")
            if raw.startswith("0") and len(raw) > 1:
                try:
                    return _ConstVal("int", int(raw, 8), True)
                except ValueError:
                    return None
            return _ConstVal("int", int(raw, 10), False)
        if k == "flt":
            consume()
            raw = v.rstrip("fFlL")
            try:
                return _ConstVal("float", float(raw))
            except ValueError:
                return None
        if k == "chr":
            consume()
            u = _unescape_c_str('"' + v[1:-1] + '"')
            if u is None or not u:
                return None
            val = 0
            for ch in u:
                val = (val << 8) | ord(ch)
            return _ConstVal("int", val, len(u) > 1)
        if k == "id":
            consume()
            if v in sym_ints:
                return _ConstVal("int", sym_ints[v], False)
            if v == "true":
                return _ConstVal("int", 1)
            if v == "false":
                return _ConstVal("int", 0)
            return None
        return None

    res = parse_ternary()
    if res is None or pos[0] != len(tokens):
        return None
    # Clamp unsigned bit-NOT idioms like (~0U) / (~0ULL) nicely if negative from Python ~
    return res


# ---------------------------------------------------------------------------
# Binding generator


class Generator:
    def __init__(self, args):
        self.args = args
        self.clang_exe = args.clang or shutil.which("clang") or "clang"
        self.inc_res = [re.compile(p) for p in (args.include or [])]
        self.exc_res = [re.compile(p) for p in (args.exclude or [])]
        self.fn_inc = re.compile(args.function_regex) if args.function_regex else None
        self.fn_exc = re.compile(args.exclude_function_regex) if args.exclude_function_regex else None
        self.macro_inc = re.compile(args.macro_include) if args.macro_include else None
        self.macro_exc = re.compile(args.macro_exclude) if args.macro_exclude else None
        self.opaque_void_re = re.compile(args.opaque_as_void) if args.opaque_as_void else None
        self.input_dirs = set()
        self.input_files = set()

        # Collected declarations & symbol maps
        self.emitted_names = set()
        self.tag_to_name = {}       # (kind, usr) -> Jai name
        self.tag_defs = {}          # usr -> Cursor (definition if seen)
        self.tag_decls = {}         # usr -> Cursor (first declaration)
        self.typedef_targets = {}   # typedef_name -> Cursor
        self.typedef_for_tag = {}   # tag_usr -> preferred typedef name (from `typedef struct S S;`)
        self.enum_defs = {}         # usr -> Cursor
        self.enum_member_vals = {}  # enumerator_name -> int value
        self.ptr_typedefs = {}      # C typedef name -> Jai pointer type name
        self.int_typedefs = {}      # C typedef name -> (bits, signed)
        self.struct_size_asserts = []  # (jai_name, expected_size)

        # Output sections (ordered cleanly)
        self.sec_types = []
        self.sec_enums = []
        self.sec_structs = []
        self.sec_globals = []
        self.sec_procs = []
        self.sec_proc_fields = []
        self.sec_macros = []
        self.warnings = []
        self.used_lib = False
        self.lib_var = args.lib_var or (
            safe_ident(args.lib) if args.lib else ""
        )
        # Track dependencies that must be emitted even if outside --include
        self.needed_records = set()    # USRs needed by value (full definition)
        self.needed_opaques = {}       # USR -> (name, cursor) needed behind pointer
        self.needed_enums = set()      # USRs of enums needed
        self.emitted_record_usrs = set()
        self.emitted_enum_usrs = set()

    def warn(self, msg):
        self.warnings.append(msg)
        if not self.args.quiet:
            sys.stderr.write("c2jai: warning: %s\n" % msg)

    def file_selected(self, path):
        if not path:
            return False
        path = os.path.normpath(path)
        for rx in self.exc_res:
            if rx.search(path):
                return False
        if self.inc_res:
            return any(rx.search(path) for rx in self.inc_res)
        if path in self.input_files:
            return True
        return any(path.startswith(d + os.sep) for d in self.input_dirs)

    def claim(self, name, what, quiet=False):
        if name in self.emitted_names:
            if not quiet:
                self.warn("skipping %s '%s': already defined" % (what, name))
            return False
        self.emitted_names.add(name)
        return True

    def build_wrapper_source(self):
        lines = []
        for h in self.args.extra_header or []:
            lines.append(h)
        for hdr in self.args.headers:
            if os.path.exists(hdr):
                ap = os.path.abspath(hdr)
                self.input_files.add(os.path.normpath(ap))
                self.input_dirs.add(os.path.normpath(os.path.dirname(ap)))
                lines.append('#include "%s"' % ap)
            else:
                lines.append("#include <%s>" % hdr)
        return "\n".join(lines) + "\n"

    def clang_args(self):
        cargs = ["-x", "c", "-std=c11"]
        if self.args.target:
            cargs.append("--target=" + self.args.target)
        res = clang_resource_dir(self.clang_exe)
        if res:
            cargs.extend(["-resource-dir", res])
        cargs.extend(self.args.clang_args)
        return cargs

    def parse(self):
        wrapper = self.build_wrapper_source()
        idx = ci.Index.create()
        cargs = self.clang_args()
        tu = idx.parse(
            "__c2jai_input.h",
            args=cargs,
            unsaved_files=[("__c2jai_input.h", wrapper)],
            options=ci.TranslationUnit.PARSE_DETAILED_PROCESSING_RECORD,
        )
        errors = [d for d in tu.diagnostics if d.severity >= ci.Diagnostic.Error]
        if errors:
            for d in errors[:10]:
                sys.stderr.write("c2jai: clang error: %s\n" % d)
            if not self.args.ignore_errors:
                sys.exit(1)
        return tu, wrapper, cargs

    # ---- Type translation ----

    def prim_type(self, ty):
        k = ty.kind
        if k == ci.TypeKind.VOID:
            return "void"
        if k == ci.TypeKind.BOOL:
            return "bool"
        if k == ci.TypeKind.SCHAR:
            return "s8"
        if k in (ci.TypeKind.CHAR_S, ci.TypeKind.CHAR_U, ci.TypeKind.UCHAR):
            return "u8"
        if k == ci.TypeKind.SHORT:
            return "s16"
        if k == ci.TypeKind.USHORT:
            return "u16"
        if k == ci.TypeKind.INT:
            return "s32"
        if k == ci.TypeKind.UINT:
            return "u32"
        if k in (ci.TypeKind.LONG, ci.TypeKind.LONGLONG):
            sz = ty.get_size()
            return "s32" if sz == 4 else "s64"
        if k in (ci.TypeKind.ULONG, ci.TypeKind.ULONGLONG):
            sz = ty.get_size()
            return "u32" if sz == 4 else "u64"
        if k == ci.TypeKind.FLOAT:
            return "float32"
        if k == ci.TypeKind.DOUBLE:
            return "float64"
        return None

    @staticmethod
    def is_unnamed_decl(decl):
        sp = decl.spelling or ""
        return (
            not sp
            or decl.is_anonymous()
            or "(unnamed at " in sp
            or "(anonymous at " in sp
        )

    def jai_record_name(self, decl):
        usr = decl.get_usr()
        if usr in self.tag_to_name:
            return self.tag_to_name[usr]
        if usr in self.typedef_for_tag:
            return self.typedef_for_tag[usr]
        if not self.is_unnamed_decl(decl):
            return safe_ident(decl.spelling)
        return None

    def jai_enum_name(self, decl):
        usr = decl.get_usr()
        if usr in self.tag_to_name:
            return self.tag_to_name[usr]
        if usr in self.typedef_for_tag:
            return self.typedef_for_tag[usr]
        if not self.is_unnamed_decl(decl):
            return safe_ident(decl.spelling)
        return None

    def is_va_list_type(self, ty):
        sp = ty.spelling.replace("const ", "").strip()
        if sp in ("va_list", "__builtin_va_list", "__gnuc_va_list"):
            return True
        can = ty.get_canonical()
        if can.kind == ci.TypeKind.CONSTANTARRAY and "__va_list_tag" in can.spelling:
            return True
        if can.kind == ci.TypeKind.POINTER and "__va_list_tag" in can.get_pointee().spelling:
            return True
        if can.kind == ci.TypeKind.RECORD and "__va_list" in can.spelling:
            return True
        return False

    def is_unsupported_type(self, ty, is_param=False):
        if self.is_va_list_type(ty):
            return "va_list"
        can = ty.get_canonical()
        k = can.kind
        if k in (
            ci.TypeKind.LONGDOUBLE,
            ci.TypeKind.COMPLEX,
            ci.TypeKind.INT128,
            ci.TypeKind.UINT128,
            ci.TypeKind.FLOAT16,
            ci.TypeKind.HALF,
            ci.TypeKind.VECTOR,
            ci.TypeKind.EXTVECTOR,
        ):
            return can.spelling
        if k == ci.TypeKind.POINTER:
            pt = can.get_pointee()
            if pt.kind == ci.TypeKind.FUNCTIONPROTO:
                return self.is_unsupported_fn_type(pt)
            if pt.kind == ci.TypeKind.FUNCTIONNOPROTO:
                return self.is_unsupported_type(pt.get_result())
            return self.is_unsupported_type(pt)
        if k in (ci.TypeKind.CONSTANTARRAY, ci.TypeKind.INCOMPLETEARRAY):
            return self.is_unsupported_type(can.element_type)
        if k == ci.TypeKind.FUNCTIONPROTO:
            return self.is_unsupported_fn_type(can)
        return None

    def is_unsupported_fn_type(self, fn_ty):
        why = self.is_unsupported_type(fn_ty.get_result())
        if why:
            return why
        for pt in fn_ty.argument_types():
            why = self.is_unsupported_type(pt, is_param=True)
            if why:
                return why
        return None

    def translate_type(self, ty, in_param=False, behind_ptr=False):
        """Translates a libclang Type to Jai syntax, recording dependencies."""
        # Unwrap elaborated (`struct Foo`, `enum Bar`)
        if ty.kind == ci.TypeKind.ELABORATED:
            ty = ty.get_named_type()

        # Typedefs: keep selected typedef names and standard names clean
        if ty.kind == ci.TypeKind.TYPEDEF:
            decl = ty.get_declaration()
            name = decl.spelling
            if self.opaque_void_re and self.opaque_void_re.search(name):
                can = ty.get_canonical()
                if can.kind == ci.TypeKind.POINTER:
                    return "*void"
                if can.kind == ci.TypeKind.RECORD and behind_ptr:
                    return "void"
            if name in STD_TYPEDEFS:
                return STD_TYPEDEFS[name]
            if name in self.emitted_names or name in self.selected_typedefs:
                return safe_ident(name)
            # Typedef in an unselected header: unwrap through underlying type
            return self.translate_type(decl.underlying_typedef_type, in_param=in_param, behind_ptr=behind_ptr)

        # Primitives
        p = self.prim_type(ty)
        if p is not None:
            return p

        k = ty.kind
        if k == ci.TypeKind.POINTER:
            pt = ty.get_pointee()
            if self.opaque_void_re:
                pt_u = pt.get_named_type() if pt.kind == ci.TypeKind.ELABORATED else pt
                pt_name = ""
                if pt_u.kind == ci.TypeKind.TYPEDEF:
                    pt_name = pt_u.get_declaration().spelling
                elif pt_u.kind == ci.TypeKind.RECORD:
                    pt_name = pt_u.get_declaration().spelling
                if pt_name and self.opaque_void_re.search(pt_name):
                    return "*void"
            can_pt = pt.get_canonical()
            if can_pt.kind in (ci.TypeKind.FUNCTIONPROTO, ci.TypeKind.FUNCTIONNOPROTO):
                return self.translate_fn_type(pt)
            if can_pt.kind == ci.TypeKind.VOID:
                return "*void"
            if can_pt.kind in (ci.TypeKind.CHAR_S, ci.TypeKind.CHAR_U, ci.TypeKind.UCHAR, ci.TypeKind.SCHAR):
                # In Jai C interop, `char *` is `*u8` so string literals convert implicitly!
                if pt.kind == ci.TypeKind.TYPEDEF and pt.get_declaration().spelling in self.selected_typedefs:
                    return "*" + safe_ident(pt.get_declaration().spelling)
                if can_pt.kind in (ci.TypeKind.CHAR_S, ci.TypeKind.CHAR_U):
                    return "*u8"
                return "*" + self.prim_type(can_pt)
            return "*" + self.translate_type(pt, in_param=False, behind_ptr=True)

        if k == ci.TypeKind.CONSTANTARRAY:
            if in_param:
                # C array parameters decay to pointers
                return "*" + self.translate_type(ty.element_type, in_param=False, behind_ptr=True)
            elem = self.translate_type(ty.element_type, in_param=False, behind_ptr=behind_ptr)
            return "[%d] %s" % (ty.element_count, elem)

        if k == ci.TypeKind.INCOMPLETEARRAY:
            if in_param:
                return "*" + self.translate_type(ty.element_type, in_param=False, behind_ptr=True)
            elem = self.translate_type(ty.element_type, in_param=False, behind_ptr=behind_ptr)
            return "[0] %s" % elem

        if k == ci.TypeKind.RECORD:
            decl = ty.get_declaration()
            usr = decl.get_usr()
            name = self.jai_record_name(decl)
            if name:
                if behind_ptr:
                    if usr not in self.selected_record_usrs:
                        self.needed_opaques.setdefault(usr, (name, decl))
                else:
                    if usr not in self.selected_record_usrs:
                        self.needed_records.add(usr)
                return name
            # Anonymous record inline
            return self.render_record_body(decl, indent=0)

        if k == ci.TypeKind.ENUM:
            decl = ty.get_declaration()
            usr = decl.get_usr()
            name = self.jai_enum_name(decl)
            if name and (usr in self.selected_enum_usrs or usr in self.enum_defs):
                if usr not in self.selected_enum_usrs:
                    self.needed_enums.add(usr)
                return name
            # Anonymous or external enum: use its underlying integer type
            return self.prim_type(decl.enum_type.get_canonical()) or "s32"

        if k in (ci.TypeKind.FUNCTIONPROTO, ci.TypeKind.FUNCTIONNOPROTO):
            return self.translate_fn_type(ty)

        # Fallback to canonical
        can = ty.get_canonical()
        if can != ty:
            return self.translate_type(can, in_param=in_param, behind_ptr=behind_ptr)
        return "*void"

    def translate_fn_type(self, fn_ty, include_type_kw=False):
        proto = fn_ty if fn_ty.kind in (ci.TypeKind.FUNCTIONPROTO, ci.TypeKind.FUNCTIONNOPROTO) else fn_ty.get_canonical()
        params = []
        if proto.kind == ci.TypeKind.FUNCTIONPROTO:
            for pt in proto.argument_types():
                params.append(self.translate_type(pt, in_param=True))
            if proto.is_function_variadic():
                params.append("args: ..")
        ret_ty = proto.get_result()
        ret_str = self.translate_type(ret_ty)
        prefix = "#type " if include_type_kw else ""
        if ret_str == "void":
            return "%s(%s) #c_call" % (prefix, ", ".join(params))
        if ret_str.startswith("("):
            ret_str = "#type " + ret_str
        return "%s(%s) -> %s #c_call" % (prefix, ", ".join(params), ret_str)

    # ---- Struct / union layout rendering ----

    def render_record_body(self, cursor, indent=0):
        """Renders a struct or union body matching clang's exact byte size & offsets."""
        rec_ty = cursor.type
        is_union = cursor.kind == ci.CursorKind.UNION_DECL
        total_size = rec_ty.get_size()
        total_align = rec_ty.get_align()
        if total_size < 0:
            return "union {}" if is_union else "struct {}"

        # Collect direct fields & anonymous nested records in declaration order.
        raw_items = []
        children = list(cursor.get_children())
        # Note: in libclang, an anonymous struct/union field appears as a
        # STRUCT_DECL/UNION_DECL child (with is_anonymous() == True), NOT a
        # FIELD_DECL, unless it has a field name. When a named field's type is
        # an inline anonymous struct/union (`struct { int x; } a;`), both the
        # STRUCT_DECL and the FIELD_DECL appear as siblings; skip the
        # STRUCT_DECL when followed by a FIELD_DECL referencing it!
        field_type_usrs = set()
        for ch in children:
            if ch.kind == ci.CursorKind.FIELD_DECL:
                ft = ch.type
                while ft.kind in (ci.TypeKind.CONSTANTARRAY, ci.TypeKind.INCOMPLETEARRAY):
                    ft = ft.element_type
                if ft.kind == ci.TypeKind.ELABORATED:
                    ft = ft.get_named_type()
                if ft.kind == ci.TypeKind.RECORD:
                    field_type_usrs.add(ft.get_declaration().get_usr())

        for ch in children:
            if ch.kind == ci.CursorKind.FIELD_DECL:
                raw_items.append(("field", ch))
            elif ch.kind in (ci.CursorKind.STRUCT_DECL, ci.CursorKind.UNION_DECL):
                if ch.is_anonymous() and ch.get_usr() not in field_type_usrs:
                    raw_items.append(("anon", ch))

        if not raw_items:
            if total_size > 0:
                pad = "    " * (indent + 1)
                end_pad = "    " * indent
                return "%s {\n%s_opaque: [%d] u8;\n%s}" % (
                    "union" if is_union else "struct",
                    pad,
                    total_size,
                    end_pad,
                )
            return "union {}" if is_union else "struct {}"

        pad = "    " * (indent + 1)
        end_pad = "    " * indent

        if is_union:
            lines = ["union {"]
            max_sz = 0
            max_al = 1
            bf_idx = 0
            for kind, ch in raw_items:
                if kind == "anon":
                    body = self.render_record_body(ch, indent + 1)
                    lines.append(pad + body)
                    sz = max(ch.type.get_size(), 0)
                    al = max(ch.type.get_align(), 1)
                else:
                    if ch.is_bitfield():
                        bw = ch.get_bitfield_width()
                        bbytes = max(1, (bw + 7) // 8)
                        bt = {1: "u8", 2: "u16", 4: "u32", 8: "u64"}.get(bbytes, "[%d] u8" % bbytes)
                        lines.append("%s_bitfield_%d: %s;  // %s: %d" % (pad, bf_idx, bt, ch.spelling, bw))
                        bf_idx += 1
                        sz, al = bbytes, min(bbytes, 8)
                    else:
                        fname = safe_ident(ch.spelling, "_field")
                        ft_str = self.render_field_type(ch, indent + 1)
                        lines.append("%s%s: %s;" % (pad, fname, ft_str))
                        sz = max(ch.type.get_size(), 0)
                        al = max(ch.type.get_align(), 1)
                max_sz = max(max_sz, sz)
                max_al = max(max_al, al)
            if total_align > max_al and is_pow2(total_align):
                lines.append("%s_align_pad: [%d] u8 #align %d;" % (pad, total_size, total_align))
            elif total_size > align_up(max_sz, max_al):
                lines.append("%s_size_pad: [%d] u8;" % (pad, total_size))
            lines.append(end_pad + "}")
            return "\n".join(lines)

        # ---- Struct layout: verify every field offset against clang ----
        # Detect whether the struct is packed (any field offset < natural alignment)
        packed = False
        for kind, ch in raw_items:
            if kind == "field" and not ch.is_bitfield():
                off_bits = rec_ty.get_offset(ch.spelling) if ch.spelling else ch.get_field_offsetof()
                if off_bits < 0:
                    off_bits = ch.get_field_offsetof()
                fal = max(ch.type.get_align(), 1)
                if off_bits >= 0 and ((off_bits % 8) != 0 or ((off_bits // 8) % fal) != 0):
                    packed = True
                    break

        lines = ["struct #no_padding {" if packed else "struct {"]
        cur_byte = 0
        struct_align = 1
        pad_idx = 0
        bf_idx = 0
        i = 0
        used_names = set()

        def unique_name(base):
            n = base
            k = 1
            while n in used_names:
                n = "%s_%d" % (base, k)
                k += 1
            used_names.add(n)
            return n

        while i < len(raw_items):
            kind, ch = raw_items[i]
            if kind == "field" and ch.is_bitfield():
                # Gather contiguous run of bitfields
                run = []
                while i < len(raw_items) and raw_items[i][0] == "field" and raw_items[i][1].is_bitfield():
                    run.append(raw_items[i][1])
                    i += 1
                # Determine byte span of this bitfield run
                first_bit = run[0].get_field_offsetof()
                last = run[-1]
                last_end_bit = last.get_field_offsetof() + max(last.get_bitfield_width(), 0)
                start_byte = max(cur_byte, first_bit // 8) if first_bit >= 0 else cur_byte
                # Find the start byte of the next non-bitfield field (or end of struct)
                next_byte = total_size
                if i < len(raw_items):
                    nk, nch = raw_items[i]
                    nb = nch.get_field_offsetof() if nk == "field" else -1
                    if nb >= 0:
                        next_byte = nb // 8
                end_byte = max(start_byte, (last_end_bit + 7) // 8)
                # Prefer a single integer backing field when the unit fits cleanly
                max_unit_align = max(max(bf.type.get_align(), 1) for bf in run)
                if packed:
                    max_unit_align = 1
                span = end_byte - start_byte
                # Round up to unit size if it doesn't cross next_byte
                if span <= 4 and start_byte % 4 == 0 and start_byte + 4 <= next_byte and max_unit_align == 4:
                    end_byte = start_byte + 4
                    span = 4
                elif span <= 8 and start_byte % 8 == 0 and start_byte + 8 <= next_byte and max_unit_align == 8:
                    end_byte = start_byte + 8
                    span = 8
                elif span <= 2 and start_byte % 2 == 0 and start_byte + 2 <= next_byte and max_unit_align == 2:
                    end_byte = start_byte + 2
                    span = 2
                if start_byte > cur_byte:
                    gap = start_byte - cur_byte
                    lines.append("%s%s: [%d] u8;" % (pad, unique_name("_pad_%d" % pad_idx), gap))
                    pad_idx += 1
                    cur_byte = start_byte
                desc = ", ".join(
                    "%s:%d" % (bf.spelling or "_", bf.get_bitfield_width()) for bf in run
                )
                if span == 0:
                    continue
                if not packed and span == 4 and start_byte % 4 == 0 and max_unit_align <= 4:
                    bt, bal = "u32", 4
                elif not packed and span == 8 and start_byte % 8 == 0 and max_unit_align <= 8:
                    bt, bal = "u64", 8
                elif not packed and span == 2 and start_byte % 2 == 0 and max_unit_align <= 2:
                    bt, bal = "u16", 2
                elif span == 1:
                    bt, bal = "u8", 1
                else:
                    bt, bal = "[%d] u8" % span, 1
                align_sfx = ""
                if not packed and max_unit_align > bal and is_pow2(max_unit_align) and start_byte % max_unit_align == 0:
                    align_sfx = " #align %d" % max_unit_align
                    bal = max_unit_align
                lines.append("%s%s: %s%s;  // bitfields: %s" % (pad, unique_name("_bitfield_%d" % bf_idx), bt, align_sfx, desc))
                bf_idx += 1
                cur_byte = start_byte + span
                struct_align = max(struct_align, bal)
                continue

            i += 1
            if kind == "anon":
                sz = max(ch.type.get_size(), 0)
                al = 1 if packed else max(ch.type.get_align(), 1)
                # Try to find offset from first inner field of the anonymous record
                off_bits = self._first_field_offset_bits(rec_ty, ch)
                nat = align_up(cur_byte, al)
                if off_bits is not None and off_bits // 8 > nat:
                    gap = off_bits // 8 - cur_byte
                    lines.append("%s%s: [%d] u8;" % (pad, unique_name("_pad_%d" % pad_idx), gap))
                    pad_idx += 1
                    cur_byte = off_bits // 8
                else:
                    cur_byte = nat
                body = self.render_record_body(ch, indent + 1)
                lines.append(pad + body)
                cur_byte += sz
                struct_align = max(struct_align, al)
            else:
                fname = unique_name(safe_ident(ch.spelling, "_field"))
                ft = ch.type
                sz = max(ft.get_size(), 0)
                al = 1 if packed else max(ft.get_align(), 1)
                off_bits = ch.get_field_offsetof()
                off_byte = off_bits // 8 if off_bits >= 0 else align_up(cur_byte, al)
                nat = align_up(cur_byte, al)
                align_sfx = ""
                if off_byte > nat:
                    # Check if a clean power-of-two #align lands at off_byte
                    placed = False
                    if not packed:
                        cand = max(al * 2, 2)
                        while cand <= off_byte and cand <= 4096:
                            if align_up(cur_byte, cand) == off_byte:
                                align_sfx = " #align %d" % cand
                                al = cand
                                placed = True
                                break
                            cand *= 2
                    if not placed:
                        gap = off_byte - cur_byte
                        lines.append("%s%s: [%d] u8;" % (pad, unique_name("_pad_%d" % pad_idx), gap))
                        pad_idx += 1
                cur_byte = off_byte
                ft_str = self.render_field_type(ch, indent + 1)
                lines.append("%s%s: %s%s;" % (pad, fname, ft_str, align_sfx))
                cur_byte += sz
                struct_align = max(struct_align, al)

        # Ensure final struct size and alignment match clang exactly
        if not packed and total_align > struct_align and is_pow2(total_align):
            # Force struct alignment via a zero-size void member or tail pad
            lines.append("%s%s: void #align %d;" % (pad, unique_name("_align_end"), total_align))
            struct_align = total_align
        final_sz = cur_byte if packed else align_up(cur_byte, struct_align)
        if total_size > final_sz:
            tail = total_size - cur_byte
            if tail > 0:
                lines.append("%s%s: [%d] u8;" % (pad, unique_name("_tail_pad"), tail))
        lines.append(end_pad + "}")
        return "\n".join(lines)

    def _first_field_offset_bits(self, parent_ty, anon_cursor):
        for ch in anon_cursor.get_children():
            if ch.kind == ci.CursorKind.FIELD_DECL and ch.spelling:
                off = parent_ty.get_offset(ch.spelling)
                if off >= 0:
                    return off
            elif ch.kind in (ci.CursorKind.STRUCT_DECL, ci.CursorKind.UNION_DECL) and ch.is_anonymous():
                sub = self._first_field_offset_bits(parent_ty, ch)
                if sub is not None:
                    return sub
        return None

    def render_field_type(self, field_cursor, indent):
        ft = field_cursor.type
        # Inline anonymous struct/union field (`struct { int a; } s;` or `[4] struct { ... }`)
        arr_dims = []
        base = ft
        while base.kind == ci.TypeKind.CONSTANTARRAY:
            arr_dims.append(base.element_count)
            base = base.element_type
        if base.kind == ci.TypeKind.INCOMPLETEARRAY:
            arr_dims.append(0)
            base = base.element_type
        if base.kind == ci.TypeKind.ELABORATED:
            base = base.get_named_type()
        if base.kind == ci.TypeKind.RECORD:
            decl = base.get_declaration()
            usr = decl.get_usr()
            parents = (decl.semantic_parent, decl.lexical_parent)
            nested_here = (
                any(p is not None and p.kind in (ci.CursorKind.STRUCT_DECL, ci.CursorKind.UNION_DECL) for p in parents)
                and usr not in self.emitted_record_usrs
                and usr not in self.selected_record_usrs
            )
            if (self.is_unnamed_decl(decl) and not self.jai_record_name(decl)) or nested_here:
                defn = self.tag_defs.get(usr) or decl
                body = self.render_record_body(defn, indent)
                prefix = "".join("[%d] " % d for d in arr_dims)
                return prefix + body
        return self.translate_type(ft)

    # ---- Top-level emission ----

    def emit_enum(self, cursor, name, allow_using=True):
        usr = cursor.get_usr()
        if usr in self.emitted_enum_usrs:
            return
        self.emitted_enum_usrs.add(usr)
        base_ty = self.prim_type(cursor.enum_type.get_canonical()) or "s32"
        members = [ch for ch in cursor.get_children() if ch.kind == ci.CursorKind.ENUM_CONSTANT_DECL]
        if not members:
            return
        if not name:
            # Anonymous enum -> flat top-level constants
            for m in members:
                mn = safe_ident(m.spelling)
                val = m.enum_value
                self.enum_member_vals[m.spelling] = val
                if self.claim(mn, "enum constant", quiet=True):
                    if val > INT64_MAX:
                        self.sec_enums.append("%s : u64 : %s;" % (mn, fmt_int(val, True)))
                    else:
                        self.sec_enums.append("%s :: %s;" % (mn, fmt_int(val, val >= 0x1000)))
            return
        if not self.claim(name, "enum"):
            return
        # Check if all values look like hex/flags or small decimals
        vals = [m.enum_value for m in members]
        use_hex = any(v >= 0x10000 for v in vals)
        lines = ["%s :: enum %s {" % (name, base_ty)]
        mnames = []
        seen_in_enum = set()
        for m in members:
            mn = safe_ident(m.spelling)
            val = m.enum_value
            self.enum_member_vals[m.spelling] = val
            if mn in seen_in_enum:
                continue
            seen_in_enum.add(mn)
            mnames.append(mn)
            lines.append("    %s :: %s;" % (mn, fmt_int(val, use_hex)))
        lines.append("}")
        if allow_using and not self.args.no_using_enums:
            # Only emit `using Name;` if no member name collides with top-level names
            # (or wait until end to decide — check against planned top-level names!).
            self.pending_enum_usings.append((name, mnames))
        self.sec_enums.append("\n".join(lines))

    def emit_record(self, cursor, name, opaque_only=False):
        usr = cursor.get_usr()
        if usr in self.emitted_record_usrs:
            return
        if not self.claim(name, "struct/union"):
            return
        self.emitted_record_usrs.add(usr)
        defn = self.tag_defs.get(usr)
        if opaque_only or defn is None:
            self.sec_structs.append("%s :: struct {}" % name)
            return
        body = self.render_record_body(defn, indent=0)
        sz = defn.type.get_size()
        if not self.args.no_size_asserts and sz >= 0:
            self.sec_structs.append("%s :: %s\n#assert size_of(%s) == %d;" % (name, body, name, sz))
        else:
            self.sec_structs.append("%s :: %s" % (name, body))

    def emit_function(self, cursor):
        if cursor.storage_class == ci.StorageClass.STATIC or cursor.is_definition():
            return
        cname = cursor.spelling
        if not cname:
            return
        if self.args.symbol_prefix and not cname.startswith(self.args.symbol_prefix):
            return
        if self.fn_inc and not self.fn_inc.search(cname):
            return
        if self.fn_exc and self.fn_exc.search(cname):
            return
        why = self.is_unsupported_fn_type(cursor.type)
        if why:
            self.warn("skipping function '%s': unsupported type (%s)" % (cname, why))
            return

        jname = safe_ident(cname)
        params = []
        used_pnames = set()
        for idx, p in enumerate(cursor.get_arguments()):
            pn = safe_ident(p.spelling, "arg%d" % idx)
            base_pn = pn
            k = 1
            while pn in used_pnames:
                pn = "%s_%d" % (base_pn, k)
                k += 1
            used_pnames.add(pn)
            pt_str = self.translate_type(p.type, in_param=True)
            params.append("%s: %s" % (pn, pt_str))
        if cursor.type.is_function_variadic():
            va_name = "args"
            while va_name in used_pnames:
                va_name += "_"
            params.append("%s: .." % va_name)
        ret_str = self.translate_type(cursor.result_type)
        ret_part = "" if ret_str == "void" else " -> " + ret_str

        if self.args.proc_struct:
            if jname in self.proc_field_names:
                return
            self.proc_field_names.add(jname)
            self.sec_proc_fields.append("    %s: (%s)%s #c_call;" % (jname, ", ".join(params), ret_part))
            return

        if not self.claim(jname, "function", quiet=True):
            return
        if self.lib_var and not self.args.no_lib:
            self.used_lib = True
            if jname != cname:
                foreign = '#foreign %s "%s"' % (self.lib_var, cname)
            else:
                foreign = "#foreign %s" % self.lib_var
        else:
            if jname != cname:
                foreign = '#foreign "%s"' % cname
            else:
                foreign = "#foreign"
        self.sec_procs.append("%s :: (%s)%s %s;" % (jname, ", ".join(params), ret_part, foreign))

    def emit_extern_var(self, cursor):
        if cursor.storage_class != ci.StorageClass.EXTERN:
            return
        cname = cursor.spelling
        if not cname:
            return
        if self.args.symbol_prefix and not cname.startswith(self.args.symbol_prefix):
            return
        why = self.is_unsupported_type(cursor.type)
        if why:
            self.warn("skipping extern variable '%s': unsupported type (%s)" % (cname, why))
            return
        jname = safe_ident(cname)
        if not self.claim(jname, "variable", quiet=True):
            return
        ty_str = self.translate_type(cursor.type)
        if self.lib_var and not self.args.no_lib:
            self.used_lib = True
            if jname != cname:
                ew = '#elsewhere %s "%s"' % (self.lib_var, cname)
            else:
                ew = "#elsewhere %s" % self.lib_var
        else:
            ew = '#elsewhere "%s"' % cname if jname != cname else "#elsewhere"
        self.sec_globals.append("%s: %s %s;" % (jname, ty_str, ew))

    def collect_macros(self, tu, wrapper, cargs):
        """Extracts selected #define constants by expanding them through clang -E."""
        candidates = []
        seen = set()
        for c in tu.cursor.get_children():
            if c.kind != ci.CursorKind.MACRO_DEFINITION:
                continue
            loc_file = c.location.file.name if c.location.file else ""
            if not self.file_selected(loc_file):
                continue
            name = c.spelling
            if not name or name.startswith("_") or name in seen:
                continue
            if self.args.symbol_prefix and not name.startswith(self.args.symbol_prefix):
                continue
            if self.macro_inc and not self.macro_inc.search(name):
                continue
            if self.macro_exc and self.macro_exc.search(name):
                continue
            # Quick token check: skip empty (include guards), function-like
            # (`#define F(x)` where `(` immediately touches the name), or statements.
            toks = list(c.get_tokens())
            if len(toks) < 2:
                continue
            if toks[1].spelling == "(" and toks[0].extent.end.column == toks[1].extent.start.column:
                continue
            body_toks = [t.spelling for t in toks[1:]]
            if any(t in ("{", "}", ";", "extern", "static", "inline", "typedef", "struct", "union", "enum", "do", "while", "if", "return", "__attribute__", "__extension__") for t in body_toks):
                continue
            seen.add(name)
            candidates.append(name)

        if not candidates:
            return

        # Expand all candidate macros in one single `clang -E` invocation!
        probe_lines = [wrapper, "/* --- OJAY_MACROS_START --- */"]
        for idx, name in enumerate(candidates):
            probe_lines.append("OJAY_M_%d = %s" % (idx, name))
        with tempfile.NamedTemporaryFile(mode="w", suffix=".c", delete=False) as tf:
            tf.write("\n".join(probe_lines) + "\n")
            probe_path = tf.name
        try:
            cmd = [self.clang_exe, "-E", "-P"] + [a for a in cargs if a not in ("-x", "c")] + [probe_path]
            r = subprocess.run(cmd, capture_output=True, text=True)
            out = r.stdout
        finally:
            try:
                os.unlink(probe_path)
            except OSError:
                pass

        # Parse expanded lines
        prefix = "OJAY_M_"
        for line in out.splitlines():
            s = line.strip()
            if not s.startswith(prefix):
                continue
            eq = s.find("=")
            if eq < 0:
                continue
            try:
                idx = int(s[len(prefix) : eq].strip())
            except ValueError:
                continue
            name = candidates[idx]
            expr = s[eq + 1 :].strip()
            if not expr or expr == name:
                continue
            jname = safe_ident(name)
            if jname in self.emitted_names or jname in self.reserved_enum_member_names:
                continue
            val = eval_c_macro_expr(expr, self.enum_member_vals, self.ptr_typedefs, self.int_typedefs)
            if val is None:
                continue
            if not self.claim(jname, "macro", quiet=True):
                continue
            if val.kind == "string":
                self.sec_macros.append("%s :: %s;" % (jname, jai_escape_string(val.value)))
            elif val.kind == "float":
                self.sec_macros.append("%s :: %r;" % (jname, val.value))
            elif val.kind == "ptr":
                self.sec_macros.append("%s :: cast(%s) %s;" % (jname, val.ptr_type, fmt_int(val.value, True)))
            else:
                iv = int(val.value)
                if iv > UINT64_MAX or iv < -(1 << 63):
                    continue
                if iv > INT64_MAX:
                    self.sec_macros.append("%s : u64 : %s;" % (jname, fmt_int(iv, True)))
                else:
                    self.sec_macros.append("%s :: %s;" % (jname, fmt_int(iv, val.hex_hint)))

    def run(self):
        tu, wrapper, cargs = self.parse()
        self.selected_typedefs = set()
        self.selected_record_usrs = set()
        self.selected_enum_usrs = set()
        self.pending_enum_usings = []
        self.proc_field_names = set()
        self.reserved_enum_member_names = set()

        # Pass 1: index all declarations in the TU so we know tag definitions,
        # typedef-to-tag equivalences (`typedef struct S S;`), and selected sets.
        top = list(tu.cursor.get_children())
        selected_cursors = []

        for c in top:
            k = c.kind
            if k in (ci.CursorKind.STRUCT_DECL, ci.CursorKind.UNION_DECL):
                usr = c.get_usr()
                self.tag_decls.setdefault(usr, c)
                if c.is_definition():
                    self.tag_defs[usr] = c
            elif k == ci.CursorKind.ENUM_DECL and c.is_definition():
                self.enum_defs[c.get_usr()] = c
            elif k == ci.CursorKind.TYPEDEF_DECL:
                tname = c.spelling
                self.typedef_targets[tname] = c
                ut = c.underlying_typedef_type
                if ut.kind == ci.TypeKind.ELABORATED:
                    ut = ut.get_named_type()
                if ut.kind in (ci.TypeKind.RECORD, ci.TypeKind.ENUM):
                    decl = ut.get_declaration()
                    usr = decl.get_usr()
                    # Prefer typedef name when tag is unnamed or identical
                    if self.is_unnamed_decl(decl) or decl.spelling == tname or usr not in self.typedef_for_tag:
                        self.typedef_for_tag[usr] = safe_ident(tname)
                # Track pointer and integer typedefs for macro constant evaluation
                can = ut.get_canonical()
                if can.kind == ci.TypeKind.POINTER:
                    self.ptr_typedefs[tname] = safe_ident(tname) if self.file_selected(c.location.file.name if c.location.file else "") else "*void"
                elif can.kind in (
                    ci.TypeKind.CHAR_S, ci.TypeKind.SCHAR, ci.TypeKind.CHAR_U, ci.TypeKind.UCHAR,
                    ci.TypeKind.SHORT, ci.TypeKind.USHORT, ci.TypeKind.INT, ci.TypeKind.UINT,
                    ci.TypeKind.LONG, ci.TypeKind.ULONG, ci.TypeKind.LONGLONG, ci.TypeKind.ULONGLONG,
                ):
                    sz = can.get_size()
                    sgn = can.kind in (ci.TypeKind.CHAR_S, ci.TypeKind.SCHAR, ci.TypeKind.SHORT, ci.TypeKind.INT, ci.TypeKind.LONG, ci.TypeKind.LONGLONG)
                    if sz > 0:
                        self.int_typedefs[tname] = (sz * 8, sgn)

            loc_file = c.location.file.name if c.location.file else ""
            if self.file_selected(loc_file):
                selected_cursors.append(c)
                if k == ci.CursorKind.TYPEDEF_DECL and c.spelling not in STD_TYPEDEFS:
                    self.selected_typedefs.add(c.spelling)
                elif k in (ci.CursorKind.STRUCT_DECL, ci.CursorKind.UNION_DECL):
                    self.selected_record_usrs.add(c.get_usr())
                elif k == ci.CursorKind.ENUM_DECL:
                    self.selected_enum_usrs.add(c.get_usr())

        # Resolve tag names for selected structs/unions/enums (checking collisions with functions!)
        fn_names = set()
        for c in selected_cursors:
            if c.kind == ci.CursorKind.FUNCTION_DECL and c.storage_class != ci.StorageClass.STATIC and not c.is_definition():
                if not self.args.proc_struct:
                    fn_names.add(safe_ident(c.spelling))

        for usr in self.selected_record_usrs:
            decl = self.tag_defs.get(usr) or self.tag_decls.get(usr)
            if not decl:
                continue
            pref = self.typedef_for_tag.get(usr) or (None if self.is_unnamed_decl(decl) else safe_ident(decl.spelling))
            if pref:
                if pref in fn_names:
                    pref = pref + "_t"
                self.tag_to_name[(decl.kind, usr)] = pref
                self.tag_to_name[usr] = pref

        for usr in self.selected_enum_usrs:
            decl = self.enum_defs.get(usr)
            if not decl:
                continue
            pref = self.typedef_for_tag.get(usr) or (None if self.is_unnamed_decl(decl) else safe_ident(decl.spelling))
            if pref:
                self.tag_to_name[usr] = pref

        # Pass 2: Emit selected enums, structs/unions, typedefs, functions, extern globals.
        for c in selected_cursors:
            if c.kind == ci.CursorKind.ENUM_DECL and c.is_definition():
                name = self.jai_enum_name(c)
                self.emit_enum(c, name)

        for c in selected_cursors:
            if c.kind in (ci.CursorKind.STRUCT_DECL, ci.CursorKind.UNION_DECL):
                usr = c.get_usr()
                name = self.jai_record_name(c)
                if name and not (self.opaque_void_re and self.opaque_void_re.search(name) and usr not in self.tag_defs):
                    self.emit_record(c, name)

        for c in selected_cursors:
            if c.kind != ci.CursorKind.TYPEDEF_DECL:
                continue
            tname = c.spelling
            if not tname or tname in STD_TYPEDEFS:
                continue
            if self.opaque_void_re and self.opaque_void_re.search(tname):
                continue
            jname = safe_ident(tname)
            ut = c.underlying_typedef_type
            if ut.kind == ci.TypeKind.ELABORATED:
                ut = ut.get_named_type()
            # Skip redundant `Foo :: Foo;` where the struct/enum already took this typedef's name
            if ut.kind in (ci.TypeKind.RECORD, ci.TypeKind.ENUM):
                decl = ut.get_declaration()
                usr = decl.get_usr()
                if self.typedef_for_tag.get(usr) == jname and (
                    usr in self.emitted_record_usrs or usr in self.emitted_enum_usrs
                ):
                    continue
                if usr in self.tag_decls and usr not in self.emitted_record_usrs and ut.kind == ci.TypeKind.RECORD:
                    self.emit_record(self.tag_defs.get(usr) or self.tag_decls[usr], jname)
                    continue
                if usr in self.enum_defs and usr not in self.emitted_enum_usrs and ut.kind == ci.TypeKind.ENUM:
                    self.emit_enum(self.enum_defs[usr], jname)
                    continue
            why = self.is_unsupported_type(ut)
            if why:
                self.warn("skipping typedef '%s': unsupported type (%s)" % (tname, why))
                continue
            if not self.claim(jname, "typedef", quiet=True):
                continue
            can = ut.get_canonical()
            if can.kind == ci.TypeKind.POINTER and can.get_pointee().get_canonical().kind in (
                ci.TypeKind.FUNCTIONPROTO,
                ci.TypeKind.FUNCTIONNOPROTO,
            ):
                rhs = self.translate_fn_type(can.get_pointee(), include_type_kw=True)
            else:
                rhs = self.translate_type(ut)
            if rhs == jname:
                continue
            self.sec_types.append("%s :: %s;" % (jname, rhs))

        if not self.args.only_types:
            for c in selected_cursors:
                if c.kind == ci.CursorKind.VAR_DECL:
                    self.emit_extern_var(c)

            for c in selected_cursors:
                if c.kind == ci.CursorKind.FUNCTION_DECL:
                    self.emit_function(c)

        # Pass 3: Close transitive dependencies (types from unselected headers referenced by selected APIs)
        while True:
            did_work = False
            for usr in list(self.needed_enums):
                if usr not in self.emitted_enum_usrs and usr in self.enum_defs:
                    decl = self.enum_defs[usr]
                    name = self.jai_enum_name(decl)
                    if name:
                        self.emit_enum(decl, name, allow_using=False)
                        did_work = True
            for usr in list(self.needed_records):
                if usr not in self.emitted_record_usrs:
                    decl = self.tag_defs.get(usr) or self.tag_decls.get(usr)
                    if decl:
                        name = self.jai_record_name(decl)
                        if name:
                            self.emit_record(decl, name, opaque_only=False)
                            did_work = True
            if not did_work:
                break

        for usr, (name, decl) in list(self.needed_opaques.items()):
            if usr not in self.emitted_record_usrs and name not in self.emitted_names:
                self.emit_record(decl, name, opaque_only=True)

        # Resolve `using EnumName;` without colliding with any top-level declaration
        enum_usings = []
        used_enum_members = set(self.emitted_names)
        for ename, mnames in self.pending_enum_usings:
            if any(m in used_enum_members for m in mnames):
                # Emit non-colliding members as constants instead of `using`
                for m in mnames:
                    if m not in used_enum_members:
                        used_enum_members.add(m)
                        self.reserved_enum_member_names.add(m)
                        enum_usings.append("%s :: %s.%s;" % (m, ename, m))
            else:
                used_enum_members.update(mnames)
                self.reserved_enum_member_names.update(mnames)
                enum_usings.append("using %s;" % ename)

        # Pass 4: Macro constants
        if not self.args.no_macros and not self.args.only_functions:
            self.collect_macros(tu, wrapper, cargs)

        # Assemble output
        out = [
            "// Generated by tools/c2jai.py from: " + ", ".join(self.args.headers),
            "// Do not edit by hand; regenerate with tools/c2jai.py.",
            "",
        ]
        if self.args.target_guard:
            out.append(
                '#assert %s, "%s";'
                % (self.args.target_guard, self.args.target_guard_msg or "unsupported target for these bindings")
            )
            out.append("")
        for imp in self.args.imports or []:
            out.append('#import "%s";' % imp)
        if self.args.imports:
            out.append("")
        if self.used_lib and self.lib_var:
            kw = "#library" if self.args.local_lib else "#system_library"
            out.append('%s :: %s "%s";' % (self.lib_var, kw, self.args.lib))
            out.append("")

        def add_section(title, items):
            if not items:
                return
            out.append("// " + "-" * 70 + " " + title)
            out.append("")
            out.extend(items)
            out.append("")

        if not self.args.only_functions:
            add_section("types", self.sec_types)
            add_section("enums", self.sec_enums + enum_usings)
            add_section("structs and unions", self.sec_structs)
            add_section("constants", self.sec_macros)
        if not self.args.only_types:
            add_section("globals", self.sec_globals)
            if self.args.proc_struct and self.sec_proc_fields:
                ps = ["%s :: struct {" % self.args.proc_struct] + self.sec_proc_fields + ["}"]
                if self.args.proc_using:
                    ps.append("")
                    ps.append("%s: %s;" % (self.args.proc_using, self.args.proc_struct))
                    ps.append("using %s;" % self.args.proc_using)
                add_section("procedures", ps)
            else:
                add_section("procedures", self.sec_procs)

        return "\n".join(out).rstrip() + "\n"


def parse_args(argv):
    if "--" in argv:
        split = argv.index("--")
        ours, clang_args = argv[:split], argv[split + 1 :]
    else:
        ours, clang_args = argv, []

    ap = argparse.ArgumentParser(
        description="Generate Jai bindings from C headers using libclang."
    )
    ap.add_argument("headers", nargs="+", help="C header path(s) or <header.h> names")
    ap.add_argument("-o", "--output", help="Output .jai file (default: stdout)")
    ap.add_argument("--lib", help="Library name for #system_library / #library (e.g. libSDL3)")
    ap.add_argument("--lib-var", help="Jai identifier for the library constant")
    ap.add_argument("--local-lib", action="store_true", help="Use #library instead of #system_library")
    ap.add_argument("--no-lib", action="store_true", help="Emit #foreign without a library identifier")
    ap.add_argument("--proc-struct", help="Emit functions as #c_call fields in a struct (for dynamic loaders)")
    ap.add_argument("--proc-using", help="Declare global `<name>: <proc-struct>; using <name>;`")
    ap.add_argument("--include", action="append", help="Regex for header paths to emit (repeatable)")
    ap.add_argument("--exclude", action="append", help="Regex for header paths to skip (repeatable)")
    ap.add_argument("--function-regex", help="Only emit functions matching this regex")
    ap.add_argument("--exclude-function-regex", help="Skip functions matching this regex")
    ap.add_argument("--macro-include", help="Only emit macros matching this regex")
    ap.add_argument("--macro-exclude", help="Skip macros matching this regex")
    ap.add_argument("--symbol-prefix", help="Only emit functions/globals/macros starting with this prefix")
    ap.add_argument("--extra-header", action="append", help="Preamble line(s) before input headers")
    ap.add_argument("--import", dest="imports", action="append", help='Emit #import "<Module>"; at top')
    ap.add_argument("--target", help="Clang target triple (default: host)")
    ap.add_argument("--target-guard", help="Emit #assert <expr>, ...; at top of file")
    ap.add_argument("--target-guard-msg", help="Message for --target-guard")
    ap.add_argument("--no-using-enums", action="store_true", help="Do not emit `using Enum;`")
    ap.add_argument("--no-size-asserts", action="store_true", help="Do not emit #assert size_of(...) == N;")
    ap.add_argument("--no-macros", action="store_true", help="Do not extract #define constants")
    ap.add_argument("--opaque-as-void", help="Regex for cross-library opaque types/typedefs to emit as *void")
    ap.add_argument("--only-types", action="store_true", help="Emit types, enums, structs, and constants only")
    ap.add_argument("--only-functions", action="store_true", help="Emit functions and extern globals only")
    ap.add_argument("--clang", help="Path to clang executable")
    ap.add_argument("--ignore-errors", action="store_true", help="Proceed even if clang reports parse errors")
    ap.add_argument("-q", "--quiet", action="store_true", help="Suppress warnings")

    args = ap.parse_args(ours)
    args.clang_args = clang_args
    return args


def main():
    args = parse_args(sys.argv[1:])
    gen = Generator(args)
    text = gen.run()
    if args.output:
        os.makedirs(os.path.dirname(os.path.abspath(args.output)), exist_ok=True)
        with open(args.output, "w") as f:
            f.write(text)
    else:
        sys.stdout.write(text)
    return 0


if __name__ == "__main__":
    sys.exit(main())
