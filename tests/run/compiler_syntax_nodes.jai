// Module Compiler: the node types of type expressions (Code_Type_Instantiation:
// *T, [N]T, []T, [..]T, procedure types), procedure literals
// (Code_Procedure_Header with its arguments as Code_Declarations and a
// Code_Procedure_Body), #insert with its remove / break / continue options
// (Code_Directive_Insert) and #assert (Code_Directive_Assert): printed, and
// back through compiler_get_code unchanged or changed, then inserted.
// COMPILE_OUTPUT: cast(*int) null (CAST)
// COMPILE_OUTPUT: [4] float (TYPE_INSTANTIATION) flags ARRAY_FIXED, denotes [4]float32
// COMPILE_OUTPUT: [] string (TYPE_INSTANTIATION) flags ARRAY_VIEW, denotes []string
// COMPILE_OUTPUT: [..] *u8 (TYPE_INSTANTIATION) flags ARRAY_DYNAMIC, denotes [..]*u8
// COMPILE_OUTPUT: (int, ..string) -> bool (TYPE_INSTANTIATION) flags PROCEDURE, variadic 1, denotes (s64, ..string) -> bool
// COMPILE_OUTPUT: (s32, *u8) -> float #c_call (TYPE_INSTANTIATION) flags PROCEDURE | C_CALL, variadic -1, denotes (s32, *u8) -> float32 #c_call
// COMPILE_OUTPUT: (a: int, b := 2) -> int {
// COMPILE_OUTPUT:     return a * b;
// COMPILE_OUTPUT: } (PROCEDURE_HEADER)
// COMPILE_OUTPUT: header (s64, s64) -> s64 args: a (0 s64) b (0 s64) returns 1, body statements 1
// COMPILE_OUTPUT: {
// COMPILE_OUTPUT:     #assert size_of(int) == 8, "64-bit";
// COMPILE_OUTPUT: } (BLOCK)
// COMPILE_OUTPUT: {
// COMPILE_OUTPUT:     #insert (remove = {
// COMPILE_OUTPUT:         n -= 1;
// COMPILE_OUTPUT:     }, break = {
// COMPILE_OUTPUT:         break;
// COMPILE_OUTPUT:     }) body;
// COMPILE_OUTPUT: } (BLOCK)
#import "Basic";
#import "Compiler";
#import "Program_Print";

List :: struct { items: [8]int; count: int; }

describe :: (c: Code) -> string #compiler {
    root := compiler_get_nodes(c);
    b: String_Builder;
    print_to_builder(*b, "% (%)", expression_to_string(root), root.kind);
    if root.kind == .TYPE_INSTANTIATION {
        t := cast(*Code_Type_Instantiation) root;
        print_to_builder(*b, " flags %, denotes %", t.inst_flags, cast(Type) t.result);
    }
    return builder_to_string(*b);
}

type_of_decl :: (c: Code) -> string #compiler {
    root := compiler_get_nodes(c);
    d := cast(*Code_Declaration) (cast(*Code_Block) root).statements[0];
    t := cast(*Code_Type_Instantiation) d.type_inst;
    return tprint("% (%) flags %, variadic %, denotes %", expression_to_string(t), t.kind, t.inst_flags, t.variadic_index, cast(Type) t.result);
}

// Back through compiler_get_code (unchanged).
again :: (c: Code) -> Code #compiler {
    root := compiler_get_nodes(c);
    return compiler_get_code(root);
}

// A fixed array's dimension 3 becomes 5.
resize :: (c: Code) -> Code #compiler {
    root, all := compiler_get_nodes(c);
    for all  if it.kind == .TYPE_INSTANTIATION {
        t := cast(*Code_Type_Instantiation) it;
        if t.inst_flags & .ARRAY_FIXED { dim := cast(*Code_Literal) t.array_dimension; dim._s64 = 5; }
    }
    return compiler_get_code(root);
}

// The literal 2 in the code becomes 10.
bump :: (c: Code) -> Code #compiler {
    root, all := compiler_get_nodes(c);
    for all  if it.kind == .LITERAL {
        l := cast(*Code_Literal) it;
        if l.value_type == .INTEGER && l._s64 == 2  l._s64 = 10;
    }
    return compiler_get_code(root);
}

header_info :: (c: Code) -> string #compiler {
    root := compiler_get_nodes(c);
    h := cast(*Code_Procedure_Header) root;
    b: String_Builder;
    print_to_builder(*b, "header % args:", cast(Type) h.type);
    for h.arguments  print_to_builder(*b, " % (% %)", it.name, it.flags, cast(Type) it.type);
    print_to_builder(*b, " returns %, body statements %", h.returns.count, h.body_or_null.block.statements.count);
    return builder_to_string(*b);
}

for_expansion :: (list: *List, body: Code, flags: For_Flags) #expand {
    i := 0;
    while i < list.count {
        defer i += 1;
        `it := list.items[i];
        `it_index := i;
        #insert #run again(#code { #insert (remove = { list.items[i] = list.items[list.count - 1]; list.count -= 1; i -= 1; }, continue = skipped += 1) body; });
    }
}
skipped := 0;

#run {
    print("%\n", describe(#code cast(*int) null));
    print("%\n", describe(#code [4] float));
    print("%\n", describe(#code [] string));
    print("%\n", describe(#code [..] *u8));
    print("%\n", type_of_decl(#code { f: (int, ..string) -> bool; }));
    print("%\n", type_of_decl(#code { g: (s32, *u8) -> float #c_call; }));
    print("%\n", describe(#code (a: int, b := 2) -> int { return a * b; }));
    print("%\n", header_info(#code (a: int, b := 2) -> int { return a * b; }));
    print("%\n", describe(#code { #assert size_of(int) == 8, "64-bit"; }));
    print("%\n", describe(#code { #insert (remove = { n -= 1; }, break = break) body; }));
}

main :: () {
    p: *int = #insert #run again(#code cast(*int) null);
    print("% \n", p == null);
    #insert #run again(#code { a: [3] int; v: [] int = a; print("% %\n", a.count, type_of(v)); });
    #insert #run resize(#code { b: [3] int; print("%\n", b.count); });
    f := #insert #run bump(#code (a: int, b := 2) -> int { return a * b; });
    print("%\n", f(3, 4));
    #insert #run bump(#code { h :: (a: int, b := 2) -> int { return a + b; } print("% %\n", h(3), h(3, 1)); });
    g := #insert #run again(#code (x: int, rest: ..int) -> int { for rest x += it; return x; });
    print("%\n", g(1, 2, 3));
    #insert #run again(#code { twice :: (x: $T) -> T { return x + x; } print("% %\n", twice(21), twice(1.5)); });
    #insert #run again(#code { #assert size_of(int) == 8, "64-bit ints"; print("asserted\n"); });
    list: List;
    list.items[0] = 1; list.items[1] = 2; list.items[2] = 3; list.items[3] = 4; list.count = 4;
    for list {
        if it == 2  remove it;
        if it == 3  continue;
        print("% ", it);
    }
    print("| % % skipped %\n", list.count, list.items[1], skipped);
}
