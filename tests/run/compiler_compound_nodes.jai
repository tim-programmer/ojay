// Module Compiler: the syntax that has node types of its own now:
// declarations of several names (Code_Compound_Declaration), parallel
// assignments (a Code_Binary_Operator "=" whose sides are
// Code_Comma_Separated_Arguments), `..` arguments (unary SPREAD), `remove`
// (Code_Remove), #asm (Code_Asm), backtick names (node_flags .BACKTICK) and
// the special struct members (#as, #place, #align, #insert, anonymous
// members): printed back, typed, changed, built and inserted.
// COMPILE_OUTPUT: {
// COMPILE_OUTPUT:     a, b := 1, 2;
// COMPILE_OUTPUT:     q, r := divide(7, 2);
// COMPILE_OUTPUT:     x, y: float;
// COMPILE_OUTPUT:     u, v: int = ---;
// COMPILE_OUTPUT:     a, b = b, a + b;
// COMPILE_OUTPUT:     total := sum(..numbers);
// COMPILE_OUTPUT:     for numbers if it < 0 remove it;
// COMPILE_OUTPUT:     `count := 0;
// COMPILE_OUTPUT:     `count += 1;
// COMPILE_OUTPUT:     `defer print("done\n");
// COMPILE_OUTPUT:     `return 1;
// COMPILE_OUTPUT:     `break;
// COMPILE_OUTPUT:     #asm { nop }
// COMPILE_OUTPUT: }
// COMPILE_OUTPUT: struct {
// COMPILE_OUTPUT:     #as using base: Base;
// COMPILE_OUTPUT:     a: u8;
// COMPILE_OUTPUT:     b: s64 #align 16;
// COMPILE_OUTPUT:     #place a;
// COMPILE_OUTPUT:     c: u16;
// COMPILE_OUTPUT:     union {
// COMPILE_OUTPUT:         i: s32;
// COMPILE_OUTPUT:         f: float32;
// COMPILE_OUTPUT:     }
// COMPILE_OUTPUT:     #insert "d: int;";
// COMPILE_OUTPUT:     e, k: s16 @Pair;
// COMPILE_OUTPUT: }
// COMPILE_OUTPUT: compound (type false): q: s64 r: s64, 1 values
// COMPILE_OUTPUT: q names member 'q' (DECLARATION)
// COMPILE_OUTPUT: r names member 'r' (DECLARATION)
// COMPILE_OUTPUT: compound (type false): h: float32 w: float32, 2 values
// COMPILE_OUTPUT: spread of numbers
#import "Basic";
#import "Compiler";
#import "Program_Print";

Base :: struct { id: int; }

divide :: (a: int, b: int) -> int, int { return a / b, a % b; }
sum :: (xs: ..int) -> int {
    total := 0;
    for xs  total += it;
    return total;
}

shown :: (c: Code) -> string #compiler {
    root := compiler_get_nodes(c);
    return expression_to_string(root);
}

print_shown :: () #compiler {
    print("%\n", shown(#code {
        a, b := 1, 2;
        q, r := divide(7, 2);
        x, y: float;
        u, v: int = ---;
        a, b = b, a + b;
        total := sum(..numbers);
        for numbers  if it < 0  remove it;
        `count := 0;
        `count += 1;
        `defer print("done\n");
        `return 1;
        `break;
        #asm { nop }
    }));
    print("%\n", shown(#code struct {
        #as using base: Base;
        a: u8;
        b: s64 #align 16;
        #place a;
        c: u16;
        union { i: s32; f: float32; }
        #insert "d: int;";
        e, k: s16 @Pair;
    }));
}
#run print_shown();

// The members' types, and the names that resolve to them.
print_types :: () #compiler {
    root, all := compiler_get_nodes(#code {
        q, r := divide(7, 2);
        s := q + r;
        h, w: float32 = 1, 2;
        s = sum(..numbers);
    });
    for all {
        if it.kind == {
            case .COMPOUND_DECLARATION;
                c := cast(*Code_Compound_Declaration) it;
                print("compound (type %):", it.type != null);
                for c.members  print(" %: %", it.name, cast(Type) it.type);
                print(", % values\n", ifx c.comma_separated_assignment then c.comma_separated_assignment.arguments.count else 0);
            case .IDENT;
                id := cast(*Code_Ident) it;
                if (id.name == "q" || id.name == "r") && id.resolved_declaration
                    print("% names member '%' (%)\n", id.name, id.resolved_declaration.name, id.resolved_declaration.kind);
            case .UNARY_OPERATOR;
                u := cast(*Code_Unary_Operator) it;
                if u.operator_type == xx Operator_Type.SPREAD  print("spread of %\n", expression_to_string(u.subexpression));
        }
    }
}
#run print_types();

// Each compound declaration's values plus 10, the left side of each
// parallel assignment reversed, and each `..` argument's array doubled
// (`..doubled(x)`).
changed :: (c: Code) -> Code #compiler {
    root, all := compiler_get_nodes(c);
    for all {
        if it.kind == {
            case .COMPOUND_DECLARATION;
                d := cast(*Code_Compound_Declaration) it;
                if d.comma_separated_assignment {
                    values := d.comma_separated_assignment.arguments;
                    for i: 0..values.count - 1  values[i] = binary(#char "+", values[i], int_literal(10));
                }
            case .BINARY_OPERATOR;
                o := cast(*Code_Binary_Operator) it;
                if o.operator_type == #char "=" && o.left.kind == .COMMA_SEPARATED_ARGUMENTS {
                    left := (cast(*Code_Comma_Separated_Arguments) o.left).arguments;
                    reversed := NewArray(left.count, *Code_Node);
                    for left  reversed[left.count - 1 - it_index] = it;
                    (cast(*Code_Comma_Separated_Arguments) o.left).arguments = reversed;
                }
            case .UNARY_OPERATOR;
                u := cast(*Code_Unary_Operator) it;
                if u.operator_type == xx Operator_Type.SPREAD {
                    call := New(Code_Procedure_Call);
                    call.kind = .PROCEDURE_CALL;
                    call.procedure_expression = ident("doubled");
                    args := NewArray(1, Code_Argument);
                    args[0].expression = u.subexpression;
                    call.arguments_unsorted = args;
                    u.subexpression = call;
                }
        }
    }
    return compiler_get_code(root);
}

// The code as it was (the nodes made back into code unchanged).
rebuilt :: (c: Code) -> Code #compiler {
    root := compiler_get_nodes(c);
    return compiler_get_code(root);
}

// A struct with a member added: `name: s8 #align 8;`.
with_member :: (name: string, c: Code) -> Code #compiler {
    root := compiler_get_nodes(c);
    s := cast(*Code_Struct) root;
    d := New(Code_Declaration);
    d.kind = .DECLARATION;
    d.name = name;
    d.type_inst = ident("s8");
    d.alignment = int_literal(8);
    members: [..] *Code_Node;
    for s.block.statements  array_add(*members, it);
    array_add(*members, d);
    s.block.statements = members;
    return compiler_get_code(root);
}

// `a, b := x, y;` and `a, b = b, a;` built from scratch.
built_swap :: () -> Code #compiler {
    block := New(Code_Block);
    block.kind = .BLOCK;
    d := New(Code_Compound_Declaration);
    d.kind = .COMPOUND_DECLARATION;
    m1 := New(Code_Declaration);
    m1.kind = .DECLARATION;
    m1.name = "first";
    m2 := New(Code_Declaration);
    m2.kind = .DECLARATION;
    m2.name = "second";
    d.members = .[m1, m2];
    d.comma_separated_assignment = comma(int_literal(5), int_literal(6));
    swap := binary(#char "=", comma(ident("first"), ident("second")), comma(ident("second"), ident("first")));
    print_call := New(Code_Procedure_Call);
    print_call.kind = .PROCEDURE_CALL;
    print_call.procedure_expression = ident("print");
    args := NewArray(3, Code_Argument);
    args[0].expression = string_literal("swapped: % %\n");
    args[1].expression = ident("first");
    args[2].expression = ident("second");
    print_call.arguments_unsorted = args;
    block.statements = .[d, swap, print_call];
    return compiler_get_code(block);
}

ident :: (name: string) -> *Code_Ident #compiler {
    i := New(Code_Ident);
    i.kind = .IDENT;
    i.name = name;
    return i;
}
int_literal :: (v: int) -> *Code_Literal #compiler {
    l := New(Code_Literal);
    l.kind = .LITERAL;
    l.value_type = .INTEGER;
    l._s64 = v;
    return l;
}
string_literal :: (s: string) -> *Code_Literal #compiler {
    l := New(Code_Literal);
    l.kind = .LITERAL;
    l.value_type = .STRING;
    l._string = s;
    return l;
}
binary :: (op: u32, left: *Code_Node, right: *Code_Node) -> *Code_Binary_Operator #compiler {
    b := New(Code_Binary_Operator);
    b.kind = .BINARY_OPERATOR;
    b.operator_type = op;
    b.left = left;
    b.right = right;
    return b;
}
comma :: (a: *Code_Node, b: *Code_Node) -> *Code_Comma_Separated_Arguments #compiler {
    c := New(Code_Comma_Separated_Arguments);
    c.kind = .COMMA_SEPARATED_ARGUMENTS;
    arguments := NewArray(2, *Code_Node);  // (on the heap: the nodes outlive this call)
    arguments[0] = a;
    arguments[1] = b;
    c.arguments = arguments;
    return c;
}

doubled :: (xs: [] int) -> [] int {
    out := NewArray(xs.count, int);
    for xs  out[it_index] = it * 2;
    return out;
}

Special :: #insert #run with_member("g", #code struct {
    #as using base: Base;
    a: u8;
    b: s64 #align 16;
    #place b;
    c: u16;
    union { i: s32; f: float32; }
    #insert "d: s16;";
    e, k: s16;
});

// A macro whose code (rebuilt from its nodes) declares and changes names of
// the caller's scope and defers to the end of it.
bump :: () #expand {
    #insert #run rebuilt(#code {
        `hits += 1;
        `defer print("deferred: hits = %\n", `hits);
    });
}

takes_base :: (b: Base) -> int { return b.id; }

main :: () {
    #insert #run changed(#code {
        a, b := 1, 2;
        a, b = b, a + b;
        print("a = %, b = %\n", a, b);
    });
    numbers: [..] int;
    for 1..6  array_add(*numbers, ifx it % 2 then it else -it);
    #insert #run rebuilt(#code {
        for numbers  if it < 0  remove it;
        print("% left, sum %\n", numbers.count, sum(..numbers));
    });
    print("doubled sum %\n", #insert #run changed(#code sum(..numbers)));
    q, r := #insert #run changed(#code divide(17, 5));
    print("17 / 5 = % rest %\n", q, r);
    #insert #run built_swap();

    s: Special;
    s.id = 7;
    s.b = 1000;
    s.i = 5;
    s.e, s.k = 3, 4;
    s.g = 9;
    print("Special: size %, b at %, c at %, i at %, g at %\n", size_of(Special),
          cast(int) *s.b - cast(int) *s, cast(int) *s.c - cast(int) *s, cast(int) *s.i - cast(int) *s,
          cast(int) *s.g - cast(int) *s);
    print("as Base: %, d % e % k %\n", takes_base(s), s.d, s.e, s.k);

    {
        hits := 0;
        bump();
        bump();
        print("hits = %\n", hits);
    }

    word: s32 = 21;
    #insert #run rebuilt(#code {
        #if CPU == .X64 {
            #asm { add word, word }
        } else #if CPU == .ARM64 {
            word *= 2;  // (no #asm on AArch64 yet)
        } else {
            #asm { add word, word, word }
        }
    });
    print("word = %\n", word);
}
