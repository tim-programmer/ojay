// Module Program_Print: Code_Node trees back to source text, after Jai's
// module of the same name. Compile time only, like module Compiler.

#import "Basic";
#import "Compiler";

// Appends `node` as source text (an expression or a statement; statements in
// a block one per line, indented).
print_expression :: (builder: *String_Builder, node: *Code_Node) #compiler {
    print_node(builder, node, 0);
}

// `node` as source text (allocated with context.allocator).
expression_to_string :: (node: *Code_Node) -> string #compiler {
    b: String_Builder;
    print_node(*b, node, 0);
    return builder_to_string(*b);
}

// The text of an operator (Code_Unary_Operator / Code_Binary_Operator.operator_type).
operator_to_string :: (op: u32) -> string #compiler {
    if op < 0x100 {
        s := alloc_string(1);
        s[0] = cast(u8) op;
        return s;
    }
    if cast(Operator_Type) op == {
        case .ISEQUAL;         return "==";
        case .ISNOTEQUAL;      return "!=";
        case .LESS_EQUALS;     return "<=";
        case .GREATER_EQUALS;  return ">=";
        case .LOGICAL_AND;     return "&&";
        case .LOGICAL_OR;      return "||";
        case .SHIFT_LEFT;      return "<<";
        case .SHIFT_RIGHT;     return ">>";
        case .ROTATE_LEFT;     return "<<<";
        case .ROTATE_RIGHT;    return ">>>";
        case .PLUS_EQUALS;     return "+=";
        case .MINUS_EQUALS;    return "-=";
        case .TIMES_EQUALS;    return "*=";
        case .DIVIDE_EQUALS;   return "/=";
        case .MOD_EQUALS;      return "%=";
        case .BITWISE_AND_EQUALS; return "&=";
        case .BITWISE_OR_EQUALS;  return "|=";
        case .BITWISE_XOR_EQUALS; return "^=";
        case .SHIFT_LEFT_EQUALS;  return "<<=";
        case .SHIFT_RIGHT_EQUALS; return ">>=";
        case .ROTATE_LEFT_EQUALS;  return "<<<=";
        case .ROTATE_RIGHT_EQUALS; return ">>>=";
        case .DEREFERENCE;     return ".*";
        case .SPREAD;          return "..";
    }
    return "?";
}

#scope_file

indent :: (b: *String_Builder, depth: int) #compiler { for 1..depth  append(b, "    "); }

// How tightly a binary operator binds (higher: tighter), as in Jai.
precedence :: (op: u32) -> int #compiler {
    if op == #char "."  return 7;
    if op == #char "*" || op == #char "/" || op == #char "%" || op == #char "&" ||
       op == xx Operator_Type.SHIFT_LEFT || op == xx Operator_Type.SHIFT_RIGHT ||
       op == xx Operator_Type.ROTATE_LEFT || op == xx Operator_Type.ROTATE_RIGHT  return 5;
    if op == #char "+" || op == #char "-" || op == #char "|" || op == #char "^"  return 4;
    if op == #char "<" || op == #char ">" || op == xx Operator_Type.ISEQUAL || op == xx Operator_Type.ISNOTEQUAL ||
       op == xx Operator_Type.LESS_EQUALS || op == xx Operator_Type.GREATER_EQUALS  return 3;
    if op == xx Operator_Type.LOGICAL_AND  return 2;
    if op == xx Operator_Type.LOGICAL_OR  return 1;
    return 0;  // assignments
}

// An operand of an operator that binds `outer` tightly: in parentheses when
// it binds less tightly (or as tightly, on the right: `a - (b - c)`), and
// when it is an ifx.
operand :: (b: *String_Builder, node: *Code_Node, depth: int, outer := 6, right := false) #compiler {
    paren := false;
    if node && node.kind == .BINARY_OPERATOR {
        p := precedence((cast(*Code_Binary_Operator) node).operator_type);
        paren = p < outer || (right && p == outer);
    } else if node && node.kind == .IF_EXPRESSION {
        paren = true;
    } else if node && (node.kind == .CAST || node.kind == .PROCEDURE_HEADER ||
                       (node.kind == .UNARY_OPERATOR &&
                        (cast(*Code_Unary_Operator) node).operator_type != xx Operator_Type.DEREFERENCE)) {
        paren = outer >= 7;  // (the operand of a postfix operator: `(cast(T) x).y`, `(-x).*`)
    }
    if paren  append(b, "(");
    print_node(b, node, depth);
    if paren  append(b, ")");
}

print_node :: (b: *String_Builder, node: *Code_Node, depth: int) #compiler {
    if !node  return;
    if node.kind == {
        case .LITERAL;
            l := cast(*Code_Literal) node;
            if l.value_type == {
                case .INTEGER; print_to_builder(b, "%", l._s64);
                case .FLOAT;   print_to_builder(b, "%", l._float64);
                case .BOOL;    append(b, ifx l._s64 then "true" else "false");
                case .POINTER; append(b, "null");
                case .STRUCT;
                    info := l.struct_literal_info;
                    if info.type_expression  operand(b, info.type_expression, depth);
                    append(b, ".{");
                    for info.arguments {
                        if it_index  append(b, ", ");
                        if it.name  print_to_builder(b, "% = ", it.name.name);
                        print_node(b, it.expression, depth);
                    }
                    append(b, "}");
                case .ARRAY;
                    info := l.array_literal_info;
                    if info.element_type  operand(b, info.element_type, depth);
                    append(b, ".[");
                    for info.array_members {
                        if it_index  append(b, ", ");
                        print_node(b, it, depth);
                    }
                    append(b, "]");
                case .STRING;
                    append(b, "\"");
                    for i: 0..l._string.count - 1 {
                        c := l._string[i];
                        if c == #char "\"" || c == #char "\\"  { append(b, "\\"); append(b, c); }
                        else if c == #char "\n"  append(b, "\\n");
                        else if c == #char "\t"  append(b, "\\t");
                        else  append(b, c);
                    }
                    append(b, "\"");
            }
        case .IDENT;
            i := cast(*Code_Ident) node;
            backtick(b, node);
            if i.ident_flags & .POLYMORPHIC  append(b, "$");
            append(b, i.name);
            if i.constraint {
                append(b, ifx i.ident_flags & .INTERFACE then "/interface " else "/");
                operand(b, i.constraint, depth, 7);
            }
        case .UNARY_OPERATOR;
            u := cast(*Code_Unary_Operator) node;
            if u.operator_type == xx Operator_Type.DEREFERENCE {
                operand(b, u.subexpression, depth, 7);
                append(b, ".*");
            } else {
                append(b, operator_to_string(u.operator_type));
                operand(b, u.subexpression, depth);
            }
        case .BINARY_OPERATOR;
            o := cast(*Code_Binary_Operator) node;
            if o.operator_type == #char "." {
                if o.left  operand(b, o.left, depth, 7);
                append(b, ".");
                print_node(b, o.right, depth);
            } else {
                p := precedence(o.operator_type);
                operand(b, o.left, depth, p);
                print_to_builder(b, " % ", operator_to_string(o.operator_type));
                operand(b, o.right, depth, p, right = true);
            }
        case .PROCEDURE_CALL;
            c := cast(*Code_Procedure_Call) node;
            operand(b, c.procedure_expression, depth, 7);
            append(b, "(");
            for c.arguments_unsorted {
                if it_index  append(b, ", ");
                if it.name  print_to_builder(b, "% = ", it.name.name);
                print_node(b, it.expression, depth);
            }
            append(b, ")");
        case .CAST;
            c := cast(*Code_Cast) node;
            if c.flags & .AUTO {
                append(b, "xx ");
            } else {
                append(b, "cast");
                if c.flags & .TRUNCATE  append(b, ",trunc");
                if c.flags & .NO_CHECK  append(b, ",no_check");
                append(b, "(");
                print_node(b, c.target_type, depth);
                append(b, ") ");
            }
            operand(b, c.expression, depth);
        case .ARRAY_SUBSCRIPT;
            s := cast(*Code_Array_Subscript) node;
            operand(b, s.array_or_pointer_expression, depth, 7);
            append(b, "[");
            print_node(b, s.subscript_expression, depth);
            append(b, "]");
        case .IF_EXPRESSION;
            x := cast(*Code_If_Expression) node;
            append(b, "ifx ");
            print_node(b, x.condition, depth);
            append(b, " then ");
            print_node(b, x.then_expression, depth);
            append(b, " else ");
            print_node(b, x.else_expression, depth);
        case .BLOCK;
            append(b, "{\n");
            for (cast(*Code_Block) node).statements {
                indent(b, depth + 1);
                print_statement(b, it, depth + 1);
                append(b, "\n");
            }
            indent(b, depth);
            append(b, "}");
        case .DECLARATION;
            d := cast(*Code_Declaration) node;
            if !d.name.count && d.type_inst {  // an anonymous struct member
                print_node(b, d.type_inst, depth);
                return;
            }
            declaration_start(b, d);
            append(b, d.name);
            declaration_rest(b, d, d.expression != null, depth);
            print_node(b, d.expression, depth);
            if d.alignment {
                append(b, " #align ");
                print_node(b, d.alignment, depth);
            }
            print_notes(b, d.notes);
            append(b, ";");
        case .COMPOUND_DECLARATION;
            c := cast(*Code_Compound_Declaration) node;
            if !c.members.count  return;
            first := c.members[0];
            backtick(b, node);
            declaration_start(b, first);
            for c.members {
                if it_index  append(b, ", ");
                append(b, it.name);
            }
            declaration_rest(b, first, c.comma_separated_assignment != null, depth);
            print_node(b, c.comma_separated_assignment, depth);
            print_notes(b, first.notes);
            append(b, ";");
        case .COMMA_SEPARATED_ARGUMENTS;
            for (cast(*Code_Comma_Separated_Arguments) node).arguments {
                if it_index  append(b, ", ");
                print_node(b, it, depth);
            }
        case .REMOVE;  print_to_builder(b, "remove %;", (cast(*Code_Remove) node).name);
        case .ASM;     print_to_builder(b, "#asm {%}", (cast(*Code_Asm) node).text);
        case .IF;
            i := cast(*Code_If) node;
            if i.if_flags & .STATIC {
                append(b, "#if ");
                print_node(b, i.condition, depth);
                append(b, " ");
                print_statement(b, i.then_block, depth);
                if i.else_block {
                    else_block := i.else_block;
                    if else_block.kind == .BLOCK {  // `else #if`
                        statements := (cast(*Code_Block) else_block).statements;
                        if statements.count == 1 && statements[0].kind == .IF &&
                           (cast(*Code_If) statements[0]).if_flags & .STATIC  else_block = statements[0];
                    }
                    append(b, " else ");
                    print_statement(b, else_block, depth);
                }
                return;
            }
            if i.if_flags & .SWITCH {
                append(b, ifx i.if_flags & .COMPLETE then "if #complete " else "if ");
                print_node(b, i.condition, depth);
                append(b, " == {\n");
                if i.then_block && i.then_block.kind == .BLOCK {
                    for (cast(*Code_Block) i.then_block).statements {
                        indent(b, depth);
                        print_node(b, it, depth);
                    }
                }
                indent(b, depth);
                append(b, "}");
                return;
            }
            append(b, "if ");
            print_node(b, i.condition, depth);
            append(b, " ");
            print_statement(b, i.then_block, depth);
            if i.else_block {
                append(b, " else ");
                print_statement(b, i.else_block, depth);
            }
        case .WHILE;
            w := cast(*Code_While) node;
            append(b, "while ");
            print_node(b, w.condition, depth);
            append(b, " ");
            print_statement(b, w.block, depth);
        case .FOR;
            f := cast(*Code_For) node;
            append(b, "for ");
            if f.flags & .REVERSE  append(b, "< ");
            if f.flags & .POINTER  append(b, "* ");
            if f.index_name != "it_index"     print_to_builder(b, "%, %: ", f.ident_name, f.index_name);
            else if f.ident_name != "it"      print_to_builder(b, "%: ", f.ident_name);
            print_node(b, f.iteration_expression, depth);
            if f.iteration_expression_right {
                append(b, "..");
                print_node(b, f.iteration_expression_right, depth);
            }
            append(b, " ");
            print_statement(b, f.block, depth);
        case .RETURN;
            backtick(b, node);
            append(b, "return");
            for (cast(*Code_Return) node).arguments_unsorted {
                append(b, ifx it_index then ", " else " ");
                print_node(b, it.expression, depth);
            }
            append(b, ";");
        case .BREAK;
            backtick(b, node);
            print_to_builder(b, "break%;", label_text((cast(*Code_Break_Continue) node).label));
        case .CONTINUE;
            backtick(b, node);
            print_to_builder(b, "continue%;", label_text((cast(*Code_Break_Continue) node).label));
        case .DEFER;
            backtick(b, node);
            append(b, "defer ");
            print_statement(b, (cast(*Code_Defer) node).statement, depth);
        case .CASE;
            c := cast(*Code_Case) node;
            append(b, "case");
            if c.condition {
                append(b, " ");
                print_node(b, c.condition, depth);
            }
            for c.more_conditions {
                append(b, ", ");
                print_node(b, it, depth);
            }
            append(b, ";\n");
            if c.then_block {
                for c.then_block.statements {
                    indent(b, depth + 1);
                    print_statement(b, it, depth + 1);
                    append(b, "\n");
                }
            }
            if c.flags & .THROUGH {
                indent(b, depth + 1);
                append(b, "#through;\n");
            }
        case .DIRECTIVE;
            d := cast(*Code_Directive) node;
            if d.name == {
                case "location"; #through;
                case "exists"; #through;
                case "procedure_of_call";
                    print_to_builder(b, "#%(", d.name);
                    print_node(b, d.expression, depth);
                    append(b, ")");
                case "procedure_name";  append(b, "#procedure_name()");
                case "distinct"; #through;
                case "isa";
                    print_to_builder(b, "#type,% ", d.name);
                    print_node(b, d.expression, depth);
                case "insert";
                    append(b, "#insert ");
                    i := cast(*Code_Directive_Insert) node;
                    if i.remove_block || i.break_block || i.continue_block {
                        append(b, "(");
                        first := true;
                        option :: (b: *String_Builder, name: string, block: *Code_Block, first: *bool, depth: int) #compiler {
                            if !block  return;
                            if !first.*  append(b, ", ");
                            first.* = false;
                            print_to_builder(b, "% = ", name);
                            print_node(b, block, depth);
                        }
                        option(b, "remove", i.remove_block, *first, depth);
                        option(b, "break", i.break_block, *first, depth);
                        option(b, "continue", i.continue_block, *first, depth);
                        append(b, ") ");
                    }
                    print_node(b, d.expression, depth);
                case "assert";
                    append(b, "#assert ");
                    print_node(b, d.expression, depth);
                    m := (cast(*Code_Directive_Assert) node).message;
                    if m {
                        append(b, ", ");
                        print_node(b, m, depth);
                    }
                case;
                    print_to_builder(b, "#%", d.name);
                    if d.directive_flags & .HOST       append(b, ",host");
                    if d.directive_flags & .STALLABLE  append(b, ",stallable");
                    if d.expression {
                        append(b, " ");
                        print_node(b, d.expression, depth);
                    }
            }
        case .TYPE_INSTANTIATION;
            t := cast(*Code_Type_Instantiation) node;
            if t.inst_flags & .POINTER {
                append(b, "*");
                print_node(b, t.pointer_to, depth);
            } else if t.inst_flags & .PROCEDURE {
                append(b, "(");
                for t.argument_types {
                    if it_index  append(b, ", ");
                    if it_index == t.variadic_index && it.kind == .TYPE_INSTANTIATION {
                        append(b, "..");  // (its type is the view `[] T`)
                        print_node(b, (cast(*Code_Type_Instantiation) it).array_element_type, depth);
                    } else {
                        print_node(b, it, depth);
                    }
                }
                append(b, ")");
                if t.return_types.count == 1 {
                    append(b, " -> ");
                    print_node(b, t.return_types[0], depth);
                } else if t.return_types.count {
                    append(b, " -> (");
                    for t.return_types {
                        if it_index  append(b, ", ");
                        print_node(b, it, depth);
                    }
                    append(b, ")");
                }
                if t.inst_flags & .C_CALL  append(b, " #c_call");
            } else {
                if t.inst_flags & .ARRAY_FIXED {
                    append(b, "[");
                    print_node(b, t.array_dimension, depth);
                    append(b, "] ");
                } else {
                    append(b, ifx t.inst_flags & .ARRAY_DYNAMIC then "[..] " else "[] ");
                }
                print_node(b, t.array_element_type, depth);
            }
        case .STRUCT;
            s := cast(*Code_Struct) node;
            append(b, ifx s.struct_flags & .UNION then "union" else "struct");
            if s.arguments_block {
                append(b, " (");
                for s.arguments_block.statements {
                    if it_index  append(b, ", ");
                    if it.kind == .DECLARATION  print_parameter(b, cast(*Code_Declaration) it, depth);
                    else  print_node(b, it, depth);
                }
                append(b, ")");
            }
            print_notes(b, s.notes);
            append(b, " ");
            if s.block  print_node(b, s.block, depth);
            else  append(b, "{}");
        case .ENUM;
            e := cast(*Code_Enum) node;
            append(b, ifx e.enum_type_flags & .FLAGS then "enum_flags" else "enum");
            if e.internal_type {
                append(b, " ");
                print_node(b, e.internal_type, depth);
            }
            print_notes(b, e.notes);
            append(b, " {\n");
            if e.block {
                for e.block.statements {
                    indent(b, depth + 1);
                    if it.kind == .DECLARATION {
                        d := cast(*Code_Declaration) it;
                        append(b, d.name);
                        if d.expression {
                            append(b, " :: ");
                            print_node(b, d.expression, depth + 1);
                        }
                        print_notes(b, d.notes);
                        append(b, ";");
                    } else {
                        print_statement(b, it, depth + 1);
                    }
                    append(b, "\n");
                }
            }
            indent(b, depth);
            append(b, "}");
        case .USING;
            append(b, "using ");
            print_node(b, (cast(*Code_Using) node).expression, depth);
            append(b, ";");
        case .PUSH_CONTEXT;
            p := cast(*Code_Push_Context) node;
            append(b, "push_context ");
            print_node(b, p.context_expression, depth);
            append(b, " ");
            print_node(b, p.block, depth);
        case .PROCEDURE_HEADER;
            h := cast(*Code_Procedure_Header) node;
            if h.procedure_flags & .INSERT_GENERATOR {  // `-> T { ... }` (after #insert)
                append(b, "-> ");
                if h.returns.count  print_node(b, h.returns[0].type_inst, depth);
                append(b, " ");
                if h.body_or_null  print_node(b, h.body_or_null, depth);
                return;
            }
            append(b, "(");
            for h.arguments {
                if it_index  append(b, ", ");
                print_parameter(b, it, depth);
            }
            append(b, ")");
            if h.returns.count {
                append(b, " -> ");
                named := false;
                for h.returns  if it.name.count  named = true;
                if named || h.returns.count > 1  append(b, "(");
                for h.returns {
                    if it_index  append(b, ", ");
                    if it.name.count  print_to_builder(b, "%: ", it.name);
                    print_node(b, it.type_inst, depth);
                }
                if named || h.returns.count > 1  append(b, ")");
            }
            if h.procedure_flags & .MACRO     append(b, " #expand");
            if h.procedure_flags & .FOREIGN   append(b, " #foreign");
            else if h.procedure_flags & .C_CALL  append(b, " #c_call");
            if h.procedure_flags & .COMPILER  append(b, " #compiler");
            if h.procedure_flags & .SHORT_LAMBDA && h.body_or_null && h.body_or_null.block &&
               h.body_or_null.block.statements.count == 1 {
                append(b, " => ");
                e := h.body_or_null.block.statements[0];
                if e && e.kind == .RETURN && (cast(*Code_Return) e).arguments_unsorted.count == 1
                    e = (cast(*Code_Return) e).arguments_unsorted[0].expression;
                print_node(b, e, depth);
                return;
            }
            if h.body_or_null {
                append(b, " ");
                print_node(b, h.body_or_null, depth);
            }
        case .PROCEDURE_BODY;
            print_node(b, (cast(*Code_Procedure_Body) node).block, depth);
        case;
            append(b, "<...>");  // syntax without a node type of its own
    }
}

// A parameter: `using`, `$`, `$$`, `..`, its type and default value.
print_parameter :: (b: *String_Builder, d: *Code_Declaration, depth: int) #compiler {
    if d.flags & .USING       append(b, "using ");
    if d.flags & .BAKED       append(b, "$");
    if d.flags & .AUTO_BAKED  append(b, "$$");
    append(b, d.name);
    if d.type_inst {
        append(b, ": ");
        if d.flags & .VARARGS  append(b, "..");
        print_node(b, d.type_inst, depth);
        if d.expression  append(b, " = ");
    } else if d.expression {
        append(b, " := ");
    }
    if d.expression  print_node(b, d.expression, depth);
}

print_notes :: (b: *String_Builder, notes: [] *Code_Note) #compiler {
    for notes  print_to_builder(b, " @%", it.text);
}

// A statement: an expression or assignment gets its ';' (the other kinds
// print their own, or end with a block).
print_statement :: (b: *String_Builder, node: *Code_Node, depth: int) #compiler {
    print_node(b, node, depth);
    if node && node.kind == .DIRECTIVE {  // (`#insert -> T { ... }` ends with its block)
        x := (cast(*Code_Directive) node).expression;
        if x && x.kind == .PROCEDURE_HEADER && (cast(*Code_Procedure_Header) x).procedure_flags & .INSERT_GENERATOR  return;
    }
    if node && (node.kind == .LITERAL || node.kind == .IDENT || node.kind == .UNARY_OPERATOR ||
                node.kind == .BINARY_OPERATOR || node.kind == .PROCEDURE_CALL || node.kind == .CAST ||
                node.kind == .ARRAY_SUBSCRIPT || node.kind == .IF_EXPRESSION || node.kind == .DIRECTIVE)
        append(b, ";");
}

backtick :: (b: *String_Builder, node: *Code_Node) #compiler {
    if node.node_flags & .BACKTICK  append(b, "`");
}

// What comes before a declaration's names: a backtick, #as, using.
declaration_start :: (b: *String_Builder, d: *Code_Declaration) #compiler {
    backtick(b, d);
    if d.flags & .AS           append(b, "#as ");
    if d.flags & .USING        append(b, "using ");
}

// What comes after a declaration's names, up to the value: the type and the
// `:` / `=` / `::` / `:=` before the value (`---` when uninitialized).
declaration_rest :: (b: *String_Builder, d: *Code_Declaration, has_value: bool, depth: int) #compiler {
    if d.type_inst {
        append(b, ": ");
        print_node(b, d.type_inst, depth);
        if has_value || d.flags & .UNINITIALIZED  append(b, ifx d.flags & .IS_CONSTANT then " : " else " = ");
    } else {
        append(b, ifx d.flags & .IS_CONSTANT then " :: " else " := ");
    }
    if d.flags & .UNINITIALIZED  append(b, "---");
}

label_text :: (label: string) -> string #compiler { return ifx label.count then tprint(" %", label) else ""; }
