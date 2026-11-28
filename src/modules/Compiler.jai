// Module Compiler: the program's code as data, after Jai's module of the same
// name. Everything here runs at compile time only (#compiler procedures, used
// from #run, #insert -> ..., #modify and other #compiler procedures).
//
//   root, expressions := compiler_get_nodes(code);   // Code -> Code_Node tree
//   code := compiler_get_code(root);                 // Code_Node tree -> Code
//
// The nodes are the code as written, typechecked where it was written: each
// node's `type` is its type there and an identifier's resolved_declaration
// the Code_Declaration of what it names (null for built-in names), as far as
// the code checks there (code that uses names of a macro's caller, or is
// otherwise incomplete, leaves the parts that do not check with a null
// type). Kinds of syntax without a node type of their own (type expressions,
// procedure literals, ...) are Code_Node with kind .OTHER: compiler_get_code
// gives them back unchanged. The nodes live in compile-time memory
// (allocated with the heap, never freed).

#import "Basic";

// ------------------------------------------------------------------ nodes

Code_Node :: struct {
    Kind :: enum u16 {
        OTHER            :: 0;  // ojay: syntax without a node type of its own
        LITERAL          :: 1;
        IDENT            :: 2;
        UNARY_OPERATOR   :: 3;
        BINARY_OPERATOR  :: 4;
        PROCEDURE_CALL   :: 5;
        CAST             :: 6;
        BLOCK            :: 7;
        DECLARATION      :: 8;
        IF               :: 9;
        WHILE            :: 10;
        FOR              :: 11;
        RETURN           :: 12;
        ARRAY_SUBSCRIPT  :: 13;
        IF_EXPRESSION    :: 14;  // `ifx c then a else b`
        BREAK            :: 15;
        CONTINUE         :: 16;
        DEFER            :: 17;
        NOTE             :: 18;  // Code_Note (in a declaration's notes)
        STRUCT           :: 19;  // Code_Struct (a struct declaration's expression, in messages)
        PROCEDURE_HEADER :: 20;  // Code_Procedure_Header (a procedure declaration's expression, in messages)
        CASE             :: 21;  // Code_Case (a `case` of a switch: `if x == { case 1; ... }`)
        DIRECTIVE        :: 22;  // Code_Directive (#run, #insert, #code, #location, ...)
    }

    kind: Kind;
    node_flags: u32;
    l0, c0: s32;               // where the node starts (line, column)
    l1, c1: s32;               // where it ends (ojay: the same)
    type: *Type_Info;          // the type (null: not typechecked, or a statement)
    enclosing_load: *Message_File;  // a declaration's file (in messages), else null
    ojay_syntax: s64;          // ojay: the syntax this node was made from (for compiler_get_code)
}

// The operators: single-character ones as that character (#char "+"), the
// others as these values.
Operator_Type :: enum u32 {
    ISEQUAL          :: 0x100;  // ==
    ISNOTEQUAL       :: 0x101;  // !=
    LESS_EQUALS      :: 0x102;  // <=
    GREATER_EQUALS   :: 0x103;  // >=
    LOGICAL_AND      :: 0x104;  // &&
    LOGICAL_OR       :: 0x105;  // ||
    SHIFT_LEFT       :: 0x106;  // <<
    SHIFT_RIGHT      :: 0x107;  // >>
    PLUS_EQUALS      :: 0x110;  // +=
    MINUS_EQUALS     :: 0x111;
    TIMES_EQUALS     :: 0x112;
    DIVIDE_EQUALS    :: 0x113;
    MOD_EQUALS       :: 0x114;
    BITWISE_AND_EQUALS :: 0x115;
    BITWISE_OR_EQUALS  :: 0x116;
    BITWISE_XOR_EQUALS :: 0x117;
    SHIFT_LEFT_EQUALS  :: 0x118;
    SHIFT_RIGHT_EQUALS :: 0x119;
    DEREFERENCE      :: 0x120;  // unary: x.*
}

Code_Literal :: struct {
    #as using base: Code_Node;
    value_type: Type_Info_Tag;  // INTEGER, FLOAT, STRING, BOOL, POINTER (null), STRUCT (T.{...}), ARRAY (T.[...])
    union {
        _u64: u64;
        _s64: s64;
        _float64: float64;
        _string: string;
        struct_literal_info: *Code_Struct_Literal_Info;  // value_type STRUCT
        array_literal_info: *Code_Array_Literal_Info;    // value_type ARRAY
    }
}

// `T.{a, b, name = c}`: the type (null for `.{...}`) and the arguments as
// written (named ones with their name).
Code_Struct_Literal_Info :: struct {
    type_expression: *Code_Node;
    arguments: [] Code_Argument;
}

// `T.[a, b, c]`: the element type (null for `.[...]`) and the elements.
Code_Array_Literal_Info :: struct {
    element_type: *Code_Node;
    array_members: [] *Code_Node;
}

Code_Ident :: struct {
    #as using base: Code_Node;
    name: string;
    resolved_declaration: *Code_Declaration;  // what it names (null: not resolved, or a built-in name)
}

Code_Unary_Operator :: struct {
    #as using base: Code_Node;
    operator_type: u32;  // - + ! ~, #char "*" (address of), Operator_Type.DEREFERENCE
    subexpression: *Code_Node;
}

// Also member access (`a.b`: operator #char ".", right an identifier; an
// enum value `.B` has no left) and assignments as statements
// (`a = b`: #char "=", `a += b`: Operator_Type.PLUS_EQUALS, ...).
Code_Binary_Operator :: struct {
    #as using base: Code_Node;
    operator_type: u32;
    left: *Code_Node;
    right: *Code_Node;
}

Code_Argument :: struct {
    expression: *Code_Node;
    name: *Code_Ident;  // a named argument's name, else null
}

Code_Procedure_Call :: struct {
    #as using base: Code_Node;
    procedure_expression: *Code_Node;
    arguments_unsorted: [] Code_Argument;  // as written
    arguments_sorted: [] *Code_Node;       // ojay: the same expressions, in the order written
}

Code_Cast :: struct {
    #as using base: Code_Node;
    Flags :: enum_flags u32 {
        AUTO     :: 0x1;  // xx
        TRUNCATE :: 0x2;  // cast,trunc
        NO_CHECK :: 0x4;  // cast,no_check
    }
    target_type: *Code_Node;  // null for xx
    expression: *Code_Node;
    flags: Flags;
}

Code_Array_Subscript :: struct {
    #as using base: Code_Node;
    array_or_pointer_expression: *Code_Node;
    subscript_expression: *Code_Node;
}

Code_If_Expression :: struct {
    #as using base: Code_Node;
    condition: *Code_Node;
    then_expression: *Code_Node;
    else_expression: *Code_Node;
}

Code_Block :: struct {
    #as using base: Code_Node;
    statements: [] *Code_Node;
}

Code_Declaration :: struct {
    #as using base: Code_Node;
    Flags :: enum_flags u32 {
        IS_CONSTANT :: 0x1;  // name :: value
        UNINITIALIZED :: 0x2;  // = ---
    }
    name: string;
    type_inst: *Code_Node;   // the declared type, or null
    expression: *Code_Node;  // the value, or null
    flags: Flags;
    notes: [] *Code_Note;    // `name :: () @note { ... }`, `S :: struct @note { ... }` (in messages)
}

Code_Note :: struct {
    #as using base: Code_Node;
    text: string;  // without the '@'
}

// The expression of a struct declaration in a .TYPECHECKED message.
Code_Struct :: struct {
    #as using base: Code_Node;
    defined_type: *Type_Info_Struct;
}

// The expression of a procedure declaration in a .TYPECHECKED message
// (`type` is its Type_Info_Procedure; null for a polymorphic procedure).
Code_Procedure_Header :: struct {
    #as using base: Code_Node;
    Flags :: enum_flags u32 {
        POLYMORPHIC :: 0x1;
        MACRO       :: 0x2;  // #expand
        FOREIGN     :: 0x4;
        C_CALL      :: 0x8;
        COMPILER    :: 0x10;
    }
    name: string;
    procedure_flags: Flags;
    notes: [] *Code_Note;
}

// Also a switch, `if x == { case 1; ... case; ... }` (if_flags .SWITCH):
// condition is x and then_block a Code_Block of Code_Case nodes.
Code_If :: struct {
    #as using base: Code_Node;
    If_Flags :: enum_flags u32 {
        SWITCH   :: 0x1;  // if x == { case ...; }
        COMPLETE :: 0x2;  // if #complete x == { ... }
    }
    condition: *Code_Node;
    then_block: *Code_Node;  // a Code_Block, or the one statement written
    else_block: *Code_Node;  // null without an else
    if_flags: If_Flags;
}

// A `case v;` of a switch (condition null for the default `case;`).
Code_Case :: struct {
    #as using base: Code_Node;
    Flags :: enum_flags u32 {
        THROUGH :: 0x1;  // ends in #through
    }
    condition: *Code_Node;
    more_conditions: [] *Code_Node;  // ojay: `case a, b;`: the values after the first
    then_block: *Code_Block;         // the statements up to the next case
    owning_if: *Code_If;
    flags: Flags;
}

// A directive: #run x, #insert x, #code x, #location(x), #exists(x),
// #procedure_of_call(f(x)), #bake_arguments f(a = 1), #bake_constants ...,
// #type,distinct T / #type,isa T (name "distinct" / "isa"), and
// #caller_location, #procedure_name(), #this (no expression).
Code_Directive :: struct {
    #as using base: Code_Node;
    name: string;            // without the '#'
    expression: *Code_Node;  // the operand (#code { ... }: a Code_Block), or null
}

Code_While :: struct {
    #as using base: Code_Node;
    condition: *Code_Node;
    block: *Code_Node;
}

Code_For :: struct {
    #as using base: Code_Node;
    Flags :: enum_flags u32 {
        POINTER :: 0x1;  // for *
        REVERSE :: 0x2;  // for <
    }
    ident_name: string;                       // "it", or the name given
    index_name: string;                       // "it_index", or the name given
    iteration_expression: *Code_Node;         // the array (or the range's start)
    iteration_expression_right: *Code_Node;   // a range's end, else null
    block: *Code_Node;
    flags: Flags;
}

Code_Return :: struct {
    #as using base: Code_Node;
    arguments_unsorted: [] Code_Argument;
}

Code_Break_Continue :: struct {  // kind BREAK or CONTINUE
    #as using base: Code_Node;
    label: string;  // `break x`: "x"
}

Code_Defer :: struct {
    #as using base: Code_Node;
    statement: *Code_Node;
}

// ------------------------------------------------------------------ the message loop
//
// A `#run,stallable` (at top level) runs once the rest of the program is
// typechecked; it can intercept the compilation and get messages about it:
//
//   #run,stallable {
//       w := get_current_workspace();
//       compiler_begin_intercept(w);
//       while true {
//           message := compiler_wait_for_message();
//           if message.kind == .TYPECHECKED { ... }      // the declarations
//           if message.kind == .COMPLETE  break;
//       }
//       compiler_end_intercept(w);
//   }
//
// Messages, in order:
//   .IMPORT (Message_Import) for each imported module and .FILE (Message_File)
//   for each file of the program and its modules, then .PHASE
//   ALL_SOURCE_CODE_PARSED;
//   .TYPECHECKED (Message_Typechecked: the main program's top-level
//   declarations), then .PHASE TYPECHECKED_ALL_WE_CAN; the same again for the
//   code each round of add_build_string adds;
//   once nothing more is added: .PHASE ALL_TARGET_CODE_BUILT (the program's
//   code is generated), PRE_WRITE_EXECUTABLE and POST_WRITE_EXECUTABLE (around
//   writing the output file: ojay writes an object file, executable_name is
//   its path), then .COMPLETE.
// Code added with add_build_string is compiled into the program (and
// reported in turn) until ALL_TARGET_CODE_BUILT. ojay compiles one workspace
// into one object: there are no other workspaces.

Workspace :: s64;

Message :: struct {
    Kind :: enum u32 {
        FILE        :: 1;
        IMPORT      :: 2;
        PHASE       :: 3;
        TYPECHECKED :: 4;
        COMPLETE    :: 5;
        ERROR       :: 6;
    }
    kind: Kind;
    workspace: Workspace;
}

Typechecked :: struct (T: Type) {
    expression: *T;
    subexpressions: [] *Code_Node;  // (ojay: empty)
}

Message_Typechecked :: struct {
    #as using base: Message;
    declarations: [] Typechecked(Code_Declaration);
}

Message_Phase :: struct {
    #as using base: Message;
    Phase :: enum u32 {
        ALL_SOURCE_CODE_PARSED :: 0;
        TYPECHECKED_ALL_WE_CAN :: 1;
        ALL_TARGET_CODE_BUILT  :: 2;
        PRE_WRITE_EXECUTABLE   :: 3;
        POST_WRITE_EXECUTABLE  :: 4;
    }
    phase: Phase;
    executable_name: string;        // PRE_ / POST_WRITE_EXECUTABLE: the output file (ojay: the object file)
    executable_write_failed: bool;  // POST_WRITE_EXECUTABLE: it could not be written
}

// A module the program imports (each once, also the built-in ones).
Message_Import :: struct {
    #as using base: Message;
    module_name: string;
    fully_pathed_filename: string;  // its main file; "<Name>" for the modules that come with ojay
}

// A file of the program (the main file and the files it #loads) or of a module.
Message_File :: struct {
    #as using base: Message;
    fully_pathed_filename: string;    // "<Name>" for the modules that come with ojay
    enclosing_import: *Message_Import;  // its module (null for the main program's files)
}

Message_Complete :: struct {
    #as using base: Message;
    error_code: s32;  // 0
}

// The workspace being compiled (ojay has just the one).
get_current_workspace :: () -> Workspace #compiler { return 1; }

compiler_begin_intercept :: (w: Workspace, flags: u32 = 0) #compiler {
    assert(w == 1, "compiler_begin_intercept: ojay has only the current workspace");
    __ojay_compiler_intercept(true);
}

compiler_end_intercept :: (w: Workspace) #compiler {
    __ojay_compiler_intercept(false);
}

// The next message (waiting while the compiler works). After .COMPLETE there
// are no more: it returns .COMPLETE again.
compiler_wait_for_message :: () -> *Message #compiler {
    return cast(*Message) __ojay_compiler_wait_for_message();
}

// Adds `source` (top-level declarations) to the program being compiled.
add_build_string :: (source: string, w: Workspace = 1, loc := #caller_location) #compiler {
    __ojay_add_build_string(source, loc);
}

// ------------------------------------------------------------------ Code <-> nodes

// The nodes of `code`: the root (an expression, or a Code_Block for #code {
// ... }), and all its nodes in order (each node before the nodes inside it).
compiler_get_nodes :: (code: Code) -> root: *Code_Node, expressions: [] *Code_Node #compiler {
    root := cast(*Code_Node) __ojay_code_to_nodes(code);
    all: [..] *Code_Node;
    collect_nodes(root, *all);
    return root, all;
}

// A Code value made of the nodes under `root` (which may be changed or newly
// made: allocate new nodes with New and set their kind). It means what the
// code it came from means where that was written.
compiler_get_code :: (root: *Code_Node) -> Code #compiler {
    return __ojay_nodes_to_code(root);
}

// The nodes directly inside `node`.
get_children :: (node: *Code_Node) -> [] *Code_Node #compiler {
    children: [..] *Code_Node;
    add :: (list: *[..] *Code_Node, n: *Code_Node) { if n  array_add(list, n); }
    if node.kind == {
        case .UNARY_OPERATOR;  add(*children, (cast(*Code_Unary_Operator) node).subexpression);
        case .BINARY_OPERATOR;
            b := cast(*Code_Binary_Operator) node;
            add(*children, b.left);
            add(*children, b.right);
        case .PROCEDURE_CALL;
            c := cast(*Code_Procedure_Call) node;
            add(*children, c.procedure_expression);
            for c.arguments_unsorted  add(*children, it.expression);
        case .CAST;
            c := cast(*Code_Cast) node;
            add(*children, c.target_type);
            add(*children, c.expression);
        case .ARRAY_SUBSCRIPT;
            s := cast(*Code_Array_Subscript) node;
            add(*children, s.array_or_pointer_expression);
            add(*children, s.subscript_expression);
        case .IF_EXPRESSION;
            x := cast(*Code_If_Expression) node;
            add(*children, x.condition);
            add(*children, x.then_expression);
            add(*children, x.else_expression);
        case .BLOCK;  for (cast(*Code_Block) node).statements  add(*children, it);
        case .DECLARATION;
            d := cast(*Code_Declaration) node;
            add(*children, d.type_inst);
            add(*children, d.expression);
        case .IF;
            i := cast(*Code_If) node;
            add(*children, i.condition);
            add(*children, i.then_block);
            add(*children, i.else_block);
        case .WHILE;
            w := cast(*Code_While) node;
            add(*children, w.condition);
            add(*children, w.block);
        case .FOR;
            f := cast(*Code_For) node;
            add(*children, f.iteration_expression);
            add(*children, f.iteration_expression_right);
            add(*children, f.block);
        case .RETURN;  for (cast(*Code_Return) node).arguments_unsorted  add(*children, it.expression);
        case .DEFER;   add(*children, (cast(*Code_Defer) node).statement);
        case .LITERAL;
            l := cast(*Code_Literal) node;
            if l.value_type == .STRUCT && l.struct_literal_info {
                add(*children, l.struct_literal_info.type_expression);
                for l.struct_literal_info.arguments  add(*children, it.expression);
            } else if l.value_type == .ARRAY && l.array_literal_info {
                add(*children, l.array_literal_info.element_type);
                for l.array_literal_info.array_members  add(*children, it);
            }
        case .CASE;
            c := cast(*Code_Case) node;
            add(*children, c.condition);
            for c.more_conditions  add(*children, it);
            add(*children, c.then_block);
        case .DIRECTIVE;  add(*children, (cast(*Code_Directive) node).expression);
    }
    return children;
}

#scope_file

collect_nodes :: (node: *Code_Node, all: *[..] *Code_Node) #compiler {
    if !node  return;
    array_add(all, node);
    for get_children(node)  collect_nodes(it, all);
}
