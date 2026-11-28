// The message loop: .TYPECHECKED reports the imported modules' top-level
// declarations (with their enclosing_load's module) and the procedure bodies
// as each is checked (procedure_bodies: Code_Procedure_Body with the header
// and the block of typechecked nodes). A body that uses a name the loop has
// not added yet (main uses `generated`) is checked once the name exists.
// COMPILE_OUTPUT: module Shapes: Square (STRUCT)
// COMPILE_OUTPUT: module Shapes: area (PROCEDURE_HEADER)
// COMPILE_OUTPUT: module Shapes: SIDES (LITERAL)
// COMPILE_OUTPUT: body square (s64) -> s64: 1 statement(s), returns s64
// COMPILE_OUTPUT:     return x * x;
// COMPILE_OUTPUT:   x * x : s64
// COMPILE_OUTPUT:   x -> argument x of square
// COMPILE_OUTPUT:   x -> argument x of square
// COMPILE_OUTPUT: body report (s64): 2 statement(s)
// COMPILE_OUTPUT:     total := square(n) + area(Square.{SIDES});
// COMPILE_OUTPUT:   square(n) + area(Square.{SIDES}) : s64
// COMPILE_OUTPUT:   square(n) : s64
// COMPILE_OUTPUT:   n -> argument n of report
// COMPILE_OUTPUT:   area(Square.{SIDES}) : s64
// COMPILE_OUTPUT:   area -> area in module Shapes
// COMPILE_OUTPUT:   Square -> Square in module Shapes
// COMPILE_OUTPUT:   SIDES -> SIDES in module Shapes
// COMPILE_OUTPUT:     print("% %\n", n, total)
// COMPILE_OUTPUT:   n -> argument n of report
// COMPILE_OUTPUT:   total -> total
// COMPILE_OUTPUT: phase TYPECHECKED_ALL_WE_CAN
// COMPILE_OUTPUT: body main (): 2 statement(s)
// COMPILE_OUTPUT:     report(area(Square.{2}))
// COMPILE_OUTPUT:   area(Square.{2}) : s64
// COMPILE_OUTPUT:   area -> area in module Shapes
// COMPILE_OUTPUT:   Square -> Square in module Shapes
// COMPILE_OUTPUT:     generated()
// COMPILE_OUTPUT: body generated (): 1 statement(s)
// COMPILE_OUTPUT:     report(3)
// COMPILE_OUTPUT: phase TYPECHECKED_ALL_WE_CAN
// COMPILE_OUTPUT: calls of report: 2
#import "Basic";
#import "Compiler";
#import "Program_Print";
#import "Shapes";

square :: (x: int) -> int { return x * x; }

report :: (n: int) {
    total := square(n) + area(Square.{SIDES});
    print("% %\n", n, total);
}

// The program's own procedures (in its files and build strings; not the
// modules' or the compile-time ones).
mine :: (body: *Code_Procedure_Body) -> bool #compiler {
    return body.enclosing_load && !body.enclosing_load.enclosing_import && body.header.name.count &&
           !(body.header.procedure_flags & .COMPILER);
}

show_body :: (body: *Code_Procedure_Body) #compiler {
    h := body.header;
    print("body % %: % statement(s)", h.name, cast(Type) h.type, body.block.statements.count);
    if h.returns.count  print(", returns %", cast(Type) h.returns[0].type);
    print("\n");
    for body.block.statements {
        print("    %\n", expression_to_string(it));
        for get_all(it) {
            if it.kind == .PROCEDURE_CALL || (it.kind == .BINARY_OPERATOR && it.type)
                print("  % : %\n", expression_to_string(it), cast(Type) it.type);
            if it.kind == .IDENT {
                id := cast(*Code_Ident) it;
                d := id.resolved_declaration;
                if !d  continue;
                if d.enclosing_load && d.enclosing_load.enclosing_import
                    print("  % -> % in module %\n", id.name, d.name, d.enclosing_load.enclosing_import.module_name);
                else if d.kind == .DECLARATION && !d.enclosing_load && is_argument(h, d)
                    print("  % -> argument % of %\n", id.name, d.name, h.name);
                else if !d.enclosing_load
                    print("  % -> %\n", id.name, d.name);
            }
        }
    }
}

is_argument :: (h: *Code_Procedure_Header, d: *Code_Declaration) -> bool #compiler {
    for h.arguments  if it == d  return true;
    return false;
}

get_all :: (n: *Code_Node) -> [] *Code_Node #compiler {
    all: [..] *Code_Node;
    add :: (n: *Code_Node, all: *[..] *Code_Node) #compiler {
        array_add(all, n);
        for get_children(n)  if it.kind != .PROCEDURE_HEADER  add(it, all);
    }
    for get_children(n)  add(it, *all);
    return all;
}

#run,stallable {
    w := get_current_workspace();
    compiler_begin_intercept(w);
    added := false;
    report_calls := 0;
    while true {
        message := compiler_wait_for_message();
        if message.kind == {
            case .TYPECHECKED;
                tc := cast(*Message_Typechecked) message;
                for tc.declarations {
                    d := it.expression;
                    if d.enclosing_load && d.enclosing_load.enclosing_import && d.enclosing_load.enclosing_import.module_name == "Shapes"
                        print("module Shapes: % (%)\n", d.name, d.expression.kind);
                }
                for tc.procedure_bodies {
                    body := it.expression;
                    if !mine(body)  continue;
                    show_body(body);
                    for get_all(body.block)  if it.kind == .PROCEDURE_CALL {
                        callee := (cast(*Code_Procedure_Call) it).procedure_expression;
                        if callee.kind == .IDENT && (cast(*Code_Ident) callee).name == "report"  report_calls += 1;
                    }
                }
            case .PHASE;
                phase := cast(*Message_Phase) message;
                if phase.phase == .TYPECHECKED_ALL_WE_CAN {
                    print("phase %\n", phase.phase);
                    if !added  add_build_string("generated :: () { report(3); }");
                    added = true;
                }
            case .COMPLETE;
                print("calls of report: %\n", report_calls);
                break;
        }
    }
    compiler_end_intercept(w);
}

main :: () {
    report(area(Square.{2}));
    generated();
}
