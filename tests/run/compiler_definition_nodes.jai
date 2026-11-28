// Module Compiler: struct and enum definitions (Code_Struct, Code_Enum),
// short lambdas (Code_Procedure_Header .SHORT_LAMBDA), #if (Code_If
// .STATIC), using (Code_Using, Code_Declaration .USING) and push_context
// (Code_Push_Context) as nodes: printed back, changed, built and inserted.
// COMPILE_OUTPUT: struct @Saved {
// COMPILE_OUTPUT:     a: int;
// COMPILE_OUTPUT:     b := 2.5;
// COMPILE_OUTPUT:     NAME :: "s";
// COMPILE_OUTPUT:     using p: Vec2;
// COMPILE_OUTPUT:     tag: u8 @Short;
// COMPILE_OUTPUT: }
// COMPILE_OUTPUT: union {
// COMPILE_OUTPUT:     i: s32;
// COMPILE_OUTPUT:     f: float32;
// COMPILE_OUTPUT: }
// COMPILE_OUTPUT: struct ($T: Type, $N: int) {
// COMPILE_OUTPUT:     items: [N] T;
// COMPILE_OUTPUT:     count: int;
// COMPILE_OUTPUT: }
// COMPILE_OUTPUT: enum u8 @Palette {
// COMPILE_OUTPUT:     RED;
// COMPILE_OUTPUT:     GREEN :: 5 @Main;
// COMPILE_OUTPUT:     BLUE;
// COMPILE_OUTPUT: }
// COMPILE_OUTPUT: enum_flags {
// COMPILE_OUTPUT:     A;
// COMPILE_OUTPUT:     B;
// COMPILE_OUTPUT: }
// COMPILE_OUTPUT: (x: int) => x * 2
// COMPILE_OUTPUT: (a, b) => a + b
// COMPILE_OUTPUT: {
// COMPILE_OUTPUT:     #if CPU == .X64 {
// COMPILE_OUTPUT:         n = 1;
// COMPILE_OUTPUT:     } else #if CPU == .ARM32 {
// COMPILE_OUTPUT:         n = 2;
// COMPILE_OUTPUT:     } else {
// COMPILE_OUTPUT:         n = 3;
// COMPILE_OUTPUT:     }
// COMPILE_OUTPUT:     using v;
// COMPILE_OUTPUT:     using w := Vec2.{1, 2};
// COMPILE_OUTPUT:     push_context ctx {
// COMPILE_OUTPUT:         f();
// COMPILE_OUTPUT:     }
// COMPILE_OUTPUT: }
// COMPILE_OUTPUT: struct: 2 members, defined_type true
// COMPILE_OUTPUT: enum: 2 members, defined_type true
// COMPILE_OUTPUT:   X : true
// COMPILE_OUTPUT:   Y : true
// COMPILE_OUTPUT: lambda: short true, type (s64) -> s64
#import "Basic";
#import "Compiler";
#import "Program_Print";

Vec2 :: struct { x, y: float; }

shown :: (c: Code) -> string #compiler {
    root := compiler_get_nodes(c);
    return expression_to_string(root);
}

print_shown :: () #compiler {
    print("%\n", shown(#code struct @Saved { a: int; b := 2.5; NAME :: "s"; using p: Vec2; tag: u8 @Short; }));
    print("%\n", shown(#code union { i: s32; f: float32; }));
    print("%\n", shown(#code struct ($T: Type, $N: int) { items: [N] T; count: int; }));
    print("%\n", shown(#code enum u8 @Palette { RED; GREEN :: 5 @Main; BLUE; }));
    print("%\n", shown(#code enum_flags { A; B; }));
    print("%\n", shown(#code (x: int) => x * 2));
    print("%\n", shown(#code (a, b) => a + b));
    print("%\n", shown(#code {
        #if CPU == .X64 {
            n = 1;
        } else #if CPU == .ARM32 {
            n = 2;
        } else {
            n = 3;
        }
        using v;
        using w := Vec2.{1, 2};
        push_context ctx {
            f();
        }
    }));
}
#run print_shown();

// The types where the code was written.
print_types :: () #compiler {
    root, all := compiler_get_nodes(#code {
        S :: struct { a: int; b: Vec2; }
        E :: enum s16 { X; Y :: 7; }
        twice := (x: int) => x * 2;
    });
    for all {
        if it.kind == .STRUCT {
            s := cast(*Code_Struct) it;
            print("struct: % members, defined_type %\n", s.block.statements.count, s.defined_type != null);
        }
        if it.kind == .ENUM {
            e := cast(*Code_Enum) it;
            print("enum: % members, defined_type %\n", e.block.statements.count, e.defined_type != null);
            for e.block.statements  print("  % : %\n", (cast(*Code_Declaration) it).name, it.type != null);
        }
        if it.kind == .PROCEDURE_HEADER {
            h := cast(*Code_Procedure_Header) it;
            print("lambda: short %, type %\n", (h.procedure_flags & .SHORT_LAMBDA) != 0, cast(Type) h.type);
        }
    }
}
#run print_types();

// Every enum member's value plus 100 (members without one get one), each
// struct gets a member `extra: int = 9;`, each short lambda's expression is
// multiplied by 10, every #if is negated, and each push_context block gets a
// print first.
changed :: (c: Code) -> Code #compiler {
    root, all := compiler_get_nodes(c);
    for all {
        if it.kind == {
            case .ENUM;
                e := cast(*Code_Enum) it;
                for e.block.statements {
                    d := cast(*Code_Declaration) it;
                    d.expression = int_literal(100 + it_index);
                }
            case .STRUCT;
                s := cast(*Code_Struct) it;
                d := New(Code_Declaration);
                d.kind = .DECLARATION;
                d.name = "extra";
                d.type_inst = ident("int");
                d.expression = int_literal(9);
                members: [..] *Code_Node;
                for s.block.statements  array_add(*members, it);
                array_add(*members, d);
                s.block.statements = members;
            case .PROCEDURE_HEADER;
                h := cast(*Code_Procedure_Header) it;
                if h.procedure_flags & .SHORT_LAMBDA {
                    r := cast(*Code_Return) h.body_or_null.block.statements[0];
                    times := New(Code_Binary_Operator);
                    times.kind = .BINARY_OPERATOR;
                    times.operator_type = #char "*";
                    times.left = r.arguments_unsorted[0].expression;
                    times.right = int_literal(10);
                    r.arguments_unsorted[0].expression = times;
                }
            case .IF;
                i := cast(*Code_If) it;
                if i.if_flags & .STATIC {
                    not := New(Code_Unary_Operator);
                    not.kind = .UNARY_OPERATOR;
                    not.operator_type = #char "!";
                    not.subexpression = i.condition;
                    i.condition = not;
                }
            case .PUSH_CONTEXT;
                p := cast(*Code_Push_Context) it;
                call := New(Code_Procedure_Call);
                call.kind = .PROCEDURE_CALL;
                call.procedure_expression = ident("print");
                args := NewArray(1, Code_Argument);
                args[0].expression = string_literal("in push_context\n");
                call.arguments_unsorted = args;
                statements: [..] *Code_Node;
                array_add(*statements, call);
                for p.block.statements  array_add(*statements, it);
                p.block.statements = statements;
        }
    }
    return compiler_get_code(root);
}

// `enum { name0; name1; ... }` and `using value;` built from scratch.
built_enum :: (names: [] string) -> Code #compiler {
    e := New(Code_Enum);
    e.kind = .ENUM;
    e.internal_type = ident("u16");
    block := New(Code_Block);
    block.kind = .BLOCK;
    members: [..] *Code_Node;
    for names {
        d := New(Code_Declaration);
        d.kind = .DECLARATION;
        d.name = it;
        d.flags = .IS_CONSTANT;
        array_add(*members, d);
    }
    block.statements = members;
    e.block = block;
    return compiler_get_code(e);
}
built_using :: (name: string) -> Code #compiler {
    u := New(Code_Using);
    u.kind = .USING;
    u.expression = ident(name);
    return compiler_get_code(u);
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

Shade :: #insert #run changed(#code enum { DARK; LIGHT :: 3; });
Box :: #insert #run changed(#code struct { w, h: int; });
Size :: #insert #run built_enum(.["SMALL", "LARGE"]);

main :: () {
    print("Shade: % %\n", cast(int) Shade.DARK, cast(int) Shade.LIGHT);
    b: Box;
    print("Box: % (size %)\n", b, size_of(Box));
    print("Size: % % (%)\n", Size.SMALL, cast(int) Size.LARGE, type_info(Size).internal_type.runtime_size);

    triple := #insert #run changed(#code (x: int) => x * 3);
    print("triple(2) = %\n", triple(2));

    n := 0;
    #insert #run changed(#code { #if size_of(Vec2) == 8 { n = 1; } else { n = 2; } });
    print("n = %\n", n);

    v := Vec2.{3, 4};
    #insert #run built_using("v");
    print("x + y = %\n", x + y);

    ctx := context;
    #insert #run changed(#code { push_context ctx { print("inside\n"); } });
}
