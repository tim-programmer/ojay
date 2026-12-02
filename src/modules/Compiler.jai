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
// type). Every kind of syntax has a node type (kind .OTHER is left for
// nodes a program makes without a kind). The nodes live in compile-time
// memory (allocated with the heap, never freed).

#import "Basic";

// ------------------------------------------------------------------ nodes

Code_Node :: struct {
    Kind :: enum u16 {
        OTHER            :: 0;  // ojay: not a node of any kind (compiler_get_code refuses it)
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
        PROCEDURE_BODY   :: 23;  // Code_Procedure_Body (a procedure's body: its header and block)
        TYPE_INSTANTIATION :: 24;  // Code_Type_Instantiation (*T, []T, [N]T, [..]T, procedure types)
        ENUM             :: 25;  // Code_Enum (enum / enum_flags definitions)
        USING            :: 26;  // Code_Using (`using x;`)
        PUSH_CONTEXT     :: 27;  // Code_Push_Context (`push_context c { ... }`)
        COMPOUND_DECLARATION      :: 28;  // Code_Compound_Declaration (`a, b := 1, 2;`, `x, y: float;`)
        COMMA_SEPARATED_ARGUMENTS :: 29;  // Code_Comma_Separated_Arguments (the sides of `a, b = b, a;`, ...)
        REMOVE           :: 30;  // Code_Remove (`remove it;`)
        ASM              :: 31;  // Code_Asm (`#asm { ... }`)
    }

    Node_Flags :: enum_flags u32 {
        BACKTICK :: 0x1;  // written with a backtick, in an #expand macro: `` `x `` (a Code_Ident),
                          // `` `x := 1; `` (a declaration), `` `return ``, `` `break ``, `` `continue ``, `` `defer ``
    }

    kind: Kind;
    node_flags: Node_Flags;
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
    ROTATE_LEFT      :: 0x108;  // <<<
    ROTATE_RIGHT     :: 0x109;  // >>>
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
    ROTATE_LEFT_EQUALS  :: 0x11A;
    ROTATE_RIGHT_EQUALS :: 0x11B;
    DEREFERENCE      :: 0x120;  // unary: x.*
    SPREAD           :: 0x121;  // unary: `..x`, an argument (a call's or a struct literal's) spread out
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
    Flags :: enum_flags u32 {
        POLYMORPHIC :: 0x1;  // `$T` (a parameter's type that the call decides)
        INTERFACE   :: 0x2;  // `$T/interface X` (constraint X is an interface: T needs X's members)
    }
    name: string;
    resolved_declaration: *Code_Declaration;  // what it names (null: not resolved, or a built-in name)
    ident_flags: Flags;
    constraint: *Code_Node;  // `$T/X`: X, else null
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
        IS_CONSTANT   :: 0x1;   // name :: value
        UNINITIALIZED :: 0x2;   // = ---
        // (parameters, in Code_Procedure_Header.arguments)
        USING         :: 0x4;   // using p: T
        VARARGS       :: 0x8;   // args: ..T
        BAKED         :: 0x10;  // $N: int (a compile-time parameter)
        AUTO_BAKED    :: 0x20;  // $$x: int (baked when the argument is a constant)
        // (struct members)
        AS            :: 0x40;  // #as x: T
    }
    name: string;            // "" for an anonymous struct member (`union { ... }`: type_inst is its Code_Struct)
    type_inst: *Code_Node;   // the declared type, or null
    expression: *Code_Node;  // the value, or null
    flags: Flags;            // (USING also for `using x := ...;` and struct members `using p: T;`)
    notes: [] *Code_Note;    // `name :: () @note { ... }`, `S :: struct @note { ... }` (in messages), `x: int @note;`
    alignment: *Code_Node;   // a struct member's `#align N`, else null
}

// A declaration of several names: `a, b := 1, 2;`, `q, r := divide(7, 2);`,
// `x, y: float;` (also struct members). members has a Code_Declaration per
// name (its name, the type_inst written, which all of them share, and the
// flags; expression null); the values written are comma_separated_assignment
// (null without values).
Code_Compound_Declaration :: struct {
    #as using base: Code_Node;
    members: [] *Code_Declaration;
    comma_separated_assignment: *Code_Comma_Separated_Arguments;
}

// A list of expressions: the values of a Code_Compound_Declaration, and each
// side of a parallel assignment (`a, b = b, a;`: a Code_Binary_Operator #char "="
// whose left and right are Code_Comma_Separated_Arguments).
Code_Comma_Separated_Arguments :: struct {
    #as using base: Code_Node;
    arguments: [] *Code_Node;
}

// `remove it;` in a for loop (name: the iterator named).
Code_Remove :: struct {
    #as using base: Code_Node;
    name: string;
}

// `#asm { ... }`: the instructions as written (the text between the braces).
Code_Asm :: struct {
    #as using base: Code_Node;
    text: string;
}

Code_Note :: struct {
    #as using base: Code_Node;
    text: string;  // without the '@'
}

// `struct { ... }` / `union { ... }`, `struct ($T: Type, $N: int) { ... }`:
// also the expression of a struct declaration in a .TYPECHECKED message.
// The members are Code_Declarations (constants with IS_CONSTANT, `using`
// members with USING, `#as` members with AS, `#align N` as alignment, with
// their notes; an anonymous member `union { ... }` without a name),
// Code_Compound_Declarations (`x, y: float;`) and Code_Directives: `#place m;`
// (named "place", expression the Code_Ident m) and `#insert x;`. A #modify
// block is not shown (compiler_get_code keeps the one of the struct the node
// was made from).
Code_Struct :: struct {
    #as using base: Code_Node;
    Flags :: enum_flags u32 {
        UNION :: 0x1;
    }
    defined_type: *Type_Info_Struct;  // the struct (null: polymorphic, or not typechecked)
    block: *Code_Block;               // the members
    arguments_block: *Code_Block;     // a polymorphic struct's parameters (Code_Declarations, .BAKED), else null
    struct_flags: Flags;
    notes: [] *Code_Note;             // `struct @note { ... }`
}

// `enum u8 { A; B :: 5; }` / `enum_flags { ... }`. The members are
// Code_Declarations with IS_CONSTANT: the name, the value written (or
// null) as expression, and the member's notes.
Code_Enum :: struct {
    #as using base: Code_Node;
    Flags :: enum_flags u32 {
        FLAGS :: 0x1;  // enum_flags
    }
    defined_type: *Type_Info_Enum;  // the enum (null: not typechecked)
    internal_type: *Code_Node;      // the base type written, or null
    block: *Code_Block;             // the members
    enum_type_flags: Flags;
    notes: [] *Code_Note;           // `enum @note { ... }`
}

// `using x;` (a struct variable, or an enum type). `using x := ...;` is a
// Code_Declaration with flag USING.
Code_Using :: struct {
    #as using base: Code_Node;
    expression: *Code_Node;
}

// `push_context c { ... }`.
Code_Push_Context :: struct {
    #as using base: Code_Node;
    context_expression: *Code_Node;
    block: *Code_Block;
}

// A procedure literal `(a: int, b := 2) -> int { ... }`, also the expression
// of a procedure declaration in a .TYPECHECKED message (`type` is its
// Type_Info_Procedure; null for a polymorphic procedure). A short lambda
// (`(x) => x * 2`) has flag SHORT_LAMBDA and a body whose block is one
// Code_Return of the expression; its arguments may have neither type_inst
// nor expression (`(x) => ...`).
Code_Procedure_Header :: struct {
    #as using base: Code_Node;
    Flags :: enum_flags u32 {
        POLYMORPHIC :: 0x1;
        MACRO       :: 0x2;  // #expand
        FOREIGN     :: 0x4;
        C_CALL      :: 0x8;
        COMPILER    :: 0x10;
        SHORT_LAMBDA :: 0x20;  // ojay: `(params) => expression`
        INSERT_GENERATOR :: 0x40;  // ojay: `#insert -> T { ... }` (no arguments; the one result's type)
        NO_CALL     :: 0x80;   // ojay's value: #no_call (no other effect)
        ENTRY_POINT :: 0x100;  // ojay's value: #entry_point
        ELSEWHERE   :: 0x200;  // ojay's value: #elsewhere (defined in another object)
    }
    name: string;
    procedure_flags: Flags;
    notes: [] *Code_Note;
    arguments: [] *Code_Declaration;  // the parameters (name, type_inst, default value as expression)
    returns: [] *Code_Declaration;    // the results (type_inst; name for `-> (r: int)`)
    body_or_null: *Code_Procedure_Body;  // null for #foreign (in messages: until the body is checked)
}

// A procedure's body: in a .TYPECHECKED message (procedure_bodies) once it is
// checked, as typechecked nodes, and in a Code_Procedure_Header of code.
Code_Procedure_Body :: struct {
    #as using base: Code_Node;
    header: *Code_Procedure_Header;
    block: *Code_Block;
}

// A type expression other than a name: `*T`, `[]T`, `[N]T`, `[..]T` and
// procedure types `(A, B) -> R`. (A type written as a name is a Code_Ident.)
Code_Type_Instantiation :: struct {
    #as using base: Code_Node;
    Flags :: enum_flags u32 {
        POINTER       :: 0x1;   // *T
        ARRAY_VIEW    :: 0x2;   // []T
        ARRAY_FIXED   :: 0x4;   // [N]T
        ARRAY_DYNAMIC :: 0x8;   // [..]T
        PROCEDURE     :: 0x10;  // (A, B) -> R
        C_CALL        :: 0x20;  // #c_call procedure type
    }
    inst_flags: Flags;
    pointer_to: *Code_Node;          // POINTER: the type pointed to
    array_element_type: *Code_Node;  // ARRAY_*: the element type
    array_dimension: *Code_Node;     // ARRAY_FIXED: the count
    argument_types: [] *Code_Node;   // PROCEDURE: the parameter types
    return_types: [] *Code_Node;     // PROCEDURE: the result types
    variadic_index: s32 = -1;        // PROCEDURE: the `..T` parameter, or -1
    result: *Type_Info;              // the type it denotes (null: not typechecked)
}

// Also a switch, `if x == { case 1; ... case; ... }` (if_flags .SWITCH):
// condition is x and then_block a Code_Block of Code_Case nodes; and `#if`
// (if_flags .STATIC: then_block and else_block are Code_Blocks, which open
// no scope; `else #if` is an else_block holding the next Code_If).
Code_If :: struct {
    #as using base: Code_Node;
    If_Flags :: enum_flags u32 {
        SWITCH   :: 0x1;  // if x == { case ...; }
        COMPLETE :: 0x2;  // if #complete x == { ... }
        STATIC   :: 0x4;  // ojay: #if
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
// #type,distinct T / #type,isa T (name "distinct" / "isa"), #place m (a
// struct member; expression the Code_Ident m), #import "M" (an expression,
// `B :: #import "Basic";`, or a statement), #load "f", #library "l" /
// #system_library "l" (expression the name, a string Code_Literal), and
// #caller_location, #procedure_name(), #this (no expression).
// `#insert -> T { ... }` is an #insert whose expression is a
// Code_Procedure_Header with INSERT_GENERATOR.
Code_Directive :: struct {
    #as using base: Code_Node;
    Flags :: enum_flags u32 {
        HOST      :: 0x1;  // #run,host
        STALLABLE :: 0x2;  // #run,stallable
    }
    name: string;            // without the '#'
    expression: *Code_Node;  // the operand (#code { ... }: a Code_Block), or null
    directive_flags: Flags;
}

// #insert (a Code_Directive named "insert"; all of them have this type), with
// the options of `#insert (remove = ..., break = ..., continue = ...) body;`:
// each a Code_Block, or null when not given.
Code_Directive_Insert :: struct {
    #as using directive: Code_Directive;
    remove_block: *Code_Block;
    break_block: *Code_Block;
    continue_block: *Code_Block;
}

// `#assert condition, message;` (a Code_Directive named "assert": expression
// is the condition).
Code_Directive_Assert :: struct {
    #as using directive: Code_Directive;
    message: *Code_Node;  // or null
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
// Code added with add_build_string / add_build_file is compiled into the
// program (and reported in turn) until ALL_TARGET_CODE_BUILT. (A plain
// top-level #run can add code too: it is compiled right after that #run.)
//
// Other workspaces: compiler_create_workspace makes another program, which
// add_build_string / add_build_file (with its Workspace) fill and which is
// compiled after this one into its own object file, named by its
// Build_Options (set_build_options): output_executable_name (default: this
// object's name and the workspace's number) plus .o (or .s / .ll), in
// output_path (default: this object's directory). It is compiled with the
// same target and options; it can have its own message loop. Or the program
// that made it intercepts it (compiler_begin_intercept(w), from any
// compile-time code): then compiler_wait_for_message gives w's messages as
// w is compiled, and what is added to w meanwhile is compiled before its
// next message.
//
// Several workspaces can be intercepted at once (several made with
// compiler_create_workspace, and the current one in a #run,stallable):
// compiler_wait_for_message then takes turns among them, one message of each
// (in the order compiler_begin_intercept named them), message.workspace
// saying whose it is. A workspace that gave its .COMPLETE gives no more;
// once all of them have, .COMPLETE again (count them to know when to stop).

Workspace :: s64;

Build_Options :: struct {
    output_executable_name: string;  // the object file's name, without the extension
    output_path: string;             // its directory ("": the current workspace's object's)
}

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
    declarations: [] Typechecked(Code_Declaration);        // top-level declarations (the program's and its modules')
    procedure_bodies: [] Typechecked(Code_Procedure_Body);  // the bodies checked since the last message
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
    error_code: s32;  // 0 (an error in the workspace stops the compilation)
}

// The workspace being compiled (1: the program given on the command line).
get_current_workspace :: () -> Workspace #compiler { return __ojay_workspace_call(1, 0, ""); }

// A new, empty workspace (see above); `name` is for messages.
compiler_create_workspace :: (name := "", loc := #caller_location) -> Workspace #compiler {
    return __ojay_workspace_call(0, 0, tprint("%\n%:%", name, loc.fully_pathed_filename, loc.line_number));
}

// The output of workspace w (for the current workspace: its object file's name and directory).
get_build_options :: (w: Workspace = -1) -> Build_Options #compiler {
    if w < 0  w = get_current_workspace();
    o: Build_Options;
    o.output_executable_name = __ojay_workspace_string(0, w);
    o.output_path = __ojay_workspace_string(1, w);
    return o;
}

// Sets the output of a workspace made by compiler_create_workspace.
set_build_options :: (options: Build_Options, w: Workspace) #compiler {
    __ojay_workspace_call(4, w, options.output_executable_name);
    __ojay_workspace_call(5, w, options.output_path);
}

// Adds a file to workspace w (as if the program #loaded it, with its own
// #loads and #imports); a relative path is relative to the file of the call.
// For the current workspace (from a top-level #run or a message loop) the
// file is compiled after that #run, or before the next message.
add_build_file :: (path: string, w: Workspace = -1, loc := #caller_location) #compiler {
    full := path;
    if path.count && path[0] != #char "/" {
        dir := loc.fully_pathed_filename;
        while dir.count && dir[dir.count - 1] != #char "/"  dir.count -= 1;
        if dir.count  full = join(dir, path);
    }
    if w < 0 || w == get_current_workspace()  __ojay_add_build_string(full, true, loc);
    else  __ojay_workspace_call(3, w, full);
}

// Starts getting the messages of workspace w: the current one (only in a
// top-level #run,stallable), or one this program made with
// compiler_create_workspace (from any compile-time code; it is then
// compiled as the messages are asked for). Several can be intercepted at
// once (see above).
compiler_begin_intercept :: (w: Workspace, flags: u32 = 0) #compiler {
    __ojay_compiler_intercept(w, true);
}

compiler_end_intercept :: (w: Workspace) #compiler {
    __ojay_compiler_intercept(w, false);
}

// The next message (waiting while the compiler works). After .COMPLETE there
// are no more: it returns .COMPLETE again.
compiler_wait_for_message :: () -> *Message #compiler {
    return cast(*Message) __ojay_compiler_wait_for_message();
}

// Adds `source` (top-level declarations) to the program being compiled, or
// to workspace w (one made by compiler_create_workspace).
add_build_string :: (source: string, w: Workspace = -1, loc := #caller_location) #compiler {
    if w < 0 || w == get_current_workspace()  __ojay_add_build_string(source, false, loc);
    else  __ojay_workspace_call(2, w, source);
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
        case .IDENT;  add(*children, (cast(*Code_Ident) node).constraint);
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
            add(*children, d.alignment);
        case .COMPOUND_DECLARATION;
            d := cast(*Code_Compound_Declaration) node;
            for d.members  add(*children, it);
            add(*children, d.comma_separated_assignment);
        case .COMMA_SEPARATED_ARGUMENTS;
            for (cast(*Code_Comma_Separated_Arguments) node).arguments  add(*children, it);
        case .STRUCT;
            s := cast(*Code_Struct) node;
            add(*children, s.arguments_block);
            add(*children, s.block);
        case .ENUM;
            e := cast(*Code_Enum) node;
            add(*children, e.internal_type);
            add(*children, e.block);
        case .USING;  add(*children, (cast(*Code_Using) node).expression);
        case .PUSH_CONTEXT;
            p := cast(*Code_Push_Context) node;
            add(*children, p.context_expression);
            add(*children, p.block);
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
        case .DIRECTIVE;
            d := cast(*Code_Directive) node;
            add(*children, d.expression);
            if d.name == "insert" {
                i := cast(*Code_Directive_Insert) node;
                add(*children, i.remove_block);
                add(*children, i.break_block);
                add(*children, i.continue_block);
            } else if d.name == "assert" {
                add(*children, (cast(*Code_Directive_Assert) node).message);
            }
        case .PROCEDURE_HEADER;
            h := cast(*Code_Procedure_Header) node;
            for h.arguments  add(*children, it);
            for h.returns    add(*children, it);
            add(*children, h.body_or_null);
        case .PROCEDURE_BODY;  add(*children, (cast(*Code_Procedure_Body) node).block);
        case .TYPE_INSTANTIATION;
            t := cast(*Code_Type_Instantiation) node;
            add(*children, t.pointer_to);
            add(*children, t.array_element_type);
            add(*children, t.array_dimension);
            for t.argument_types  add(*children, it);
            for t.return_types    add(*children, it);
    }
    return children;
}

#scope_file

collect_nodes :: (node: *Code_Node, all: *[..] *Code_Node) #compiler {
    if !node  return;
    array_add(all, node);
    for get_children(node)  collect_nodes(it, all);
}
