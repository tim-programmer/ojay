// Module Compiler: polymorphic names (Code_Ident .POLYMORPHIC, `$T/X`
// with its constraint, `$T/interface X` with .INTERFACE), `#insert -> T {
// ... }` generators (Code_Procedure_Header .INSERT_GENERATOR), `#run,host`
// (Code_Directive .HOST) and #import / #load / #library as Code_Directives:
// printed back, changed, built and inserted.
// COMPILE_OUTPUT: (a: $T, b: $U/Shape, c: $V/interface Shape) -> T {
// COMPILE_OUTPUT:     return a;
// COMPILE_OUTPUT: }
// COMPILE_OUTPUT: {
// COMPILE_OUTPUT:     #insert -> string {
// COMPILE_OUTPUT:         return "x := 1;";
// COMPILE_OUTPUT:     }
// COMPILE_OUTPUT: }
// COMPILE_OUTPUT: struct {
// COMPILE_OUTPUT:     #insert -> string {
// COMPILE_OUTPUT:         return "y: int;";
// COMPILE_OUTPUT:     }
// COMPILE_OUTPUT: }
// COMPILE_OUTPUT: {
// COMPILE_OUTPUT:     B :: #import "Basic";
// COMPILE_OUTPUT:     L :: #library "libm";
// COMPILE_OUTPUT:     S :: #system_library "libc";
// COMPILE_OUTPUT:     h := #run,host 3;
// COMPILE_OUTPUT: }
// COMPILE_OUTPUT: {
// COMPILE_OUTPUT:     #import "Math";
// COMPILE_OUTPUT:     #load "other.jai";
// COMPILE_OUTPUT: }
// COMPILE_OUTPUT: $T: interface false, constraint none
// COMPILE_OUTPUT: $V: interface true, constraint Shape
#import "Basic";
#import "Compiler";
#import "Program_Print";

Shape :: struct { area: float; }
Square :: struct { area: float; side: float; }

shown :: (c: Code) -> string #compiler {
    root := compiler_get_nodes(c);
    return expression_to_string(root);
}

print_shown :: () #compiler {
    print("%\n", shown(#code (a: $T, b: $U/Shape, c: $V/interface Shape) -> T { return a; }));
    print("%\n", shown(#code { #insert -> string { return "x := 1;"; } }));
    print("%\n", shown(#code struct { #insert -> string { return "y: int;"; } }));
    print("%\n", shown(#code { B :: #import "Basic"; L :: #library "libm"; S :: #system_library "libc"; h := #run,host 3; }));
    print("%\n", shown(#code { #import "Math"; #load "other.jai"; }));
}
#run print_shown();

// The parts of the polymorphic names.
print_parts :: () #compiler {
    root, all := compiler_get_nodes(#code (a: $T, c: $V/interface Shape) -> T { return a; });
    for all {
        if it.kind != .IDENT  continue;
        i := cast(*Code_Ident) it;
        if i.ident_flags & .POLYMORPHIC
            print("$%: interface %, constraint %\n", i.name, (i.ident_flags & .INTERFACE) != 0,
                  ifx i.constraint then expression_to_string(i.constraint) else "none");
    }
}
#run print_parts();

rebuilt :: (c: Code) -> Code #compiler {
    root := compiler_get_nodes(c);
    return compiler_get_code(root);
}

// Each generator returns "generated_changed := 8;" instead.
changed :: (c: Code) -> Code #compiler {
    root, all := compiler_get_nodes(c);
    for all {
        if it.kind != .PROCEDURE_HEADER  continue;
        h := cast(*Code_Procedure_Header) it;
        if !(h.procedure_flags & .INSERT_GENERATOR)  continue;
        for h.body_or_null.block.statements {
            if it.kind != .RETURN  continue;
            l := cast(*Code_Literal) (cast(*Code_Return) it).arguments_unsorted[0].expression;
            l._string = "generated_changed := 8;";
        }
    }
    return compiler_get_code(root);
}

// `triple :: (x: $T) -> T { return x * 3; }` built from scratch.
built_triple :: () -> Code #compiler {
    t := New(Code_Ident);
    t.kind = .IDENT;
    t.name = "T";
    t.ident_flags = .POLYMORPHIC;
    x := New(Code_Declaration);
    x.kind = .DECLARATION;
    x.name = "x";
    x.type_inst = t;
    result_type := New(Code_Ident);
    result_type.kind = .IDENT;
    result_type.name = "T";
    r := New(Code_Declaration);
    r.kind = .DECLARATION;
    r.type_inst = result_type;
    x_ident := New(Code_Ident);
    x_ident.kind = .IDENT;
    x_ident.name = "x";
    three := New(Code_Literal);
    three.kind = .LITERAL;
    three.value_type = .INTEGER;
    three._s64 = 3;
    times := New(Code_Binary_Operator);
    times.kind = .BINARY_OPERATOR;
    times.operator_type = #char "*";
    times.left = x_ident;
    times.right = three;
    ret := New(Code_Return);
    ret.kind = .RETURN;
    args := NewArray(1, Code_Argument);
    args[0].expression = times;
    ret.arguments_unsorted = args;
    block := New(Code_Block);
    block.kind = .BLOCK;
    statements := NewArray(1, *Code_Node);
    statements[0] = ret;
    block.statements = statements;
    body := New(Code_Procedure_Body);
    body.kind = .PROCEDURE_BODY;
    body.block = block;
    h := New(Code_Procedure_Header);
    h.kind = .PROCEDURE_HEADER;
    arguments := NewArray(1, *Code_Declaration);
    arguments[0] = x;
    h.arguments = arguments;
    returns := NewArray(1, *Code_Declaration);
    returns[0] = r;
    h.returns = returns;
    h.body_or_null = body;
    body.header = h;
    d := New(Code_Declaration);
    d.kind = .DECLARATION;
    d.name = "triple";
    d.flags = .IS_CONSTANT;
    d.expression = h;
    return compiler_get_code(d);
}

Generated :: #insert #run rebuilt(#code struct { #insert -> string { return "member: int;"; } });

main :: () {
    #insert #run rebuilt(#code { #insert -> string { return "generated := 7;"; } });
    print("generated %\n", generated);
    #insert #run changed(#code { #insert -> string { return "generated := 7;"; } });
    print("generated_changed %\n", generated_changed);
    g: Generated;
    g.member = 5;
    print("Generated.member %\n", g.member);

    #insert #run rebuilt(#code {
        area_of :: (s: $T/interface Shape) -> float { return s.area; }
        first_of :: (a: $T, b: $U/Square) -> T { return a; }
    });
    #insert #run built_triple();
    print("area_of %\n", area_of(Square.{area = 4, side = 2}));
    print("first_of %\n", first_of("text", Square.{}));
    print("triple % %\n", triple(14), triple(0.5));

    // #run,host runs with the host's pointer size (8 on the compiling machine)
    // whatever the target's.
    host_pointer := #insert #run rebuilt(#code #run,host size_of(*void));
    print("host pointer size %\n", host_pointer);
}
