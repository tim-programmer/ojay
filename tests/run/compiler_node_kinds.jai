// Module Compiler: struct and array literals (Code_Literal .STRUCT / .ARRAY),
// switches (Code_If with .SWITCH, Code_Case) and directives (Code_Directive)
// as nodes: printed back, changed, built from scratch and inserted.
// COMPILE_OUTPUT: Point.{1, y = 2}
// COMPILE_OUTPUT: .{3, 4}
// COMPILE_OUTPUT: int.[1, 2, 3]
// COMPILE_OUTPUT: .["a", "b"]
// COMPILE_OUTPUT: #run answer()
// COMPILE_OUTPUT: #location(answer)
// COMPILE_OUTPUT: #exists(Point)
// COMPILE_OUTPUT: #procedure_of_call(answer())
// COMPILE_OUTPUT: #code a + 1
// COMPILE_OUTPUT: #type,distinct int
// COMPILE_OUTPUT: {
// COMPILE_OUTPUT:     if #complete c == {
// COMPILE_OUTPUT:     case .RED;
// COMPILE_OUTPUT:         n = 1;
// COMPILE_OUTPUT:     case .GREEN;
// COMPILE_OUTPUT:         n = 2;
// COMPILE_OUTPUT:         #through;
// COMPILE_OUTPUT:     case .BLUE;
// COMPILE_OUTPUT:         n += 3;
// COMPILE_OUTPUT:     }
// COMPILE_OUTPUT:     if x == {
// COMPILE_OUTPUT:     case 1, 2;
// COMPILE_OUTPUT:         print("small\n");
// COMPILE_OUTPUT:     case;
// COMPILE_OUTPUT:         print("other\n");
// COMPILE_OUTPUT:     }
// COMPILE_OUTPUT:     #insert body;
// COMPILE_OUTPUT:     f(#caller_location, #procedure_name());
// COMPILE_OUTPUT: }
// COMPILE_OUTPUT: Point.{1, y = int.[5, 6][1]} : Point
// COMPILE_OUTPUT: Point : Type
// COMPILE_OUTPUT: 1 : s64
// COMPILE_OUTPUT: int.[5, 6][1] : s64
// COMPILE_OUTPUT: int.[5, 6] : [2]s64
// COMPILE_OUTPUT: int : Type
// COMPILE_OUTPUT: 5 : s64
// COMPILE_OUTPUT: 6 : s64
// COMPILE_OUTPUT: 1 : s64
#import "Basic";
#import "Compiler";
#import "Program_Print";

Point :: struct { x, y: int; }
Color :: enum { RED; GREEN; BLUE; }
answer :: () -> int { return 42; }

shown :: (c: Code) -> string #compiler {
    root := compiler_get_nodes(c);
    return expression_to_string(root);
}

print_shown :: () #compiler {
    print("%\n", shown(#code Point.{1, y = 2}));
    print("%\n", shown(#code .{3, 4}));
    print("%\n", shown(#code int.[1, 2, 3]));
    print("%\n", shown(#code .["a", "b"]));
    print("%\n", shown(#code #run answer()));
    print("%\n", shown(#code #location(answer)));
    print("%\n", shown(#code #exists(Point)));
    print("%\n", shown(#code #procedure_of_call(answer())));
    print("%\n", shown(#code #code a + 1));
    print("%\n", shown(#code #type,distinct int));
    print("%\n", shown(#code {
        if #complete c == {
            case .RED;   n = 1;
            case .GREEN; n = 2; #through;
            case .BLUE;  n += 3;
        }
        if x == {
            case 1, 2; print("small\n");
            case;      print("other\n");
        }
        #insert body;
        f(#caller_location, #procedure_name());
    }));
}
#run print_shown();

// Nodes of the kinds, with their types where the code was written.
print_types :: () #compiler {
    root, all := compiler_get_nodes(#code Point.{1, y = int.[5, 6][1]});
    for all  if it.type  print("% : %\n", expression_to_string(it), cast(Type) it.type);
}
#run print_types();

// Every integer literal in a struct or array literal times ten; each case
// value of a switch plus one.
changed :: (c: Code) -> Code #compiler {
    root, all := compiler_get_nodes(c);
    for all {
        if it.kind == .LITERAL {
            l := cast(*Code_Literal) it;
            if l.value_type == .STRUCT {
                for l.struct_literal_info.arguments  times_ten(it.expression);
            } else if l.value_type == .ARRAY {
                for l.array_literal_info.array_members  times_ten(it);
            }
        }
        if it.kind == .CASE {
            c := cast(*Code_Case) it;
            if c.condition && c.condition.kind == .LITERAL {
                v := cast(*Code_Literal) c.condition;
                v._s64 += 1;
            }
            assert(c.owning_if.kind == .IF && c.owning_if.if_flags & .SWITCH);
        }
    }
    return compiler_get_code(root);
}

times_ten :: (node: *Code_Node) #compiler {
    if node.kind != .LITERAL  return;
    l := cast(*Code_Literal) node;
    l._s64 *= 10;
}

// A switch built from scratch: `if value == { case 1; print("one\n"); case; print("many\n"); }`.
built_switch :: (value: string) -> Code #compiler {
    s := New(Code_If);
    s.kind = .IF;
    s.if_flags = .SWITCH;
    s.condition = ident(value);
    cases := New(Code_Block);
    cases.kind = .BLOCK;
    list: [..] *Code_Node;
    for text, i: string.["one\n", "many\n"] {
        c := New(Code_Case);
        c.kind = .CASE;
        if i == 0  c.condition = int_literal(1);
        body := New(Code_Block);
        body.kind = .BLOCK;
        call := New(Code_Procedure_Call);
        call.kind = .PROCEDURE_CALL;
        call.procedure_expression = ident("print");
        args := NewArray(1, Code_Argument);
        args[0].expression = string_literal(text);
        call.arguments_unsorted = args;
        statements := NewArray(1, *Code_Node);
        statements[0] = call;
        body.statements = statements;
        c.then_block = body;
        c.owning_if = s;
        array_add(*list, c);
    }
    cases.statements = list;
    s.then_block = cases;
    return compiler_get_code(s);
}

// `Point.{x = a, y = b}` and `.[a, b, a + b]` built from scratch.
built_point :: (a: int, b: int) -> Code #compiler {
    l := New(Code_Literal);
    l.kind = .LITERAL;
    l.value_type = .STRUCT;
    l.struct_literal_info = New(Code_Struct_Literal_Info);
    l.struct_literal_info.type_expression = ident("Point");
    args := NewArray(2, Code_Argument);
    args[0].expression = int_literal(a);
    args[0].name = ident("x");
    args[1].expression = int_literal(b);
    args[1].name = ident("y");
    l.struct_literal_info.arguments = args;
    return compiler_get_code(l);
}
built_array :: (a: int, b: int) -> Code #compiler {
    l := New(Code_Literal);
    l.kind = .LITERAL;
    l.value_type = .ARRAY;
    l.array_literal_info = New(Code_Array_Literal_Info);
    sum := New(Code_Binary_Operator);
    sum.kind = .BINARY_OPERATOR;
    sum.operator_type = #char "+";
    sum.left = int_literal(a);
    sum.right = int_literal(b);
    members := NewArray(3, *Code_Node);
    members[0] = int_literal(a);
    members[1] = int_literal(b);
    members[2] = sum;
    l.array_literal_info.array_members = members;
    return compiler_get_code(l);
}
// `#run answer() + 1` built from scratch.
built_run :: () -> Code #compiler {
    call := New(Code_Procedure_Call);
    call.kind = .PROCEDURE_CALL;
    call.procedure_expression = ident("answer");
    plus := New(Code_Binary_Operator);
    plus.kind = .BINARY_OPERATOR;
    plus.operator_type = #char "+";
    plus.left = call;
    plus.right = int_literal(1);
    d := New(Code_Directive);
    d.kind = .DIRECTIVE;
    d.name = "run";
    d.expression = plus;
    return compiler_get_code(d);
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

main :: () {
    p := #insert #run changed(#code Point.{1, y = 2});
    print("p = %\n", p);
    a := #insert #run changed(#code int.[1, 2, 3]);
    print("a = %\n", a);
    for n: 0..3 {
        #insert #run changed(#code if n == {
            case 0; print("% was 0\n", n);
            case 1; print("% was 1\n", n);
            case;   print("% is something else\n", n);
        });
    }
    for value: 1..2  #insert #run built_switch("value");
    q := #insert #run built_point(7, 8);
    print("q = %\n", q);
    b := #insert #run built_array(3, 4);
    print("b = % (%)\n", b, type_of(b));
    print("run = %\n", #insert #run built_run());
    c := Color.GREEN;
    total := 0;
    #insert #run changed(#code if c == {
        case .RED;   total = 1;
        case .GREEN; total = 2; #through;
        case .BLUE;  total += 3;
    });
    print("total = %\n", total);
}
