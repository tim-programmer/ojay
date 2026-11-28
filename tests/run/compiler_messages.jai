// The message loop's other messages: .IMPORT and .FILE for the modules and
// files (and each declaration's enclosing_load), the declarations' typechecked
// value nodes, and the phases after typechecking (ALL_TARGET_CODE_BUILT,
// PRE_WRITE_EXECUTABLE, POST_WRITE_EXECUTABLE with the output file's name).
// COMPILE_OUTPUT: import Basic (<Basic>)
// COMPILE_OUTPUT: import Compiler (<Compiler>)
// COMPILE_OUTPUT: file <Compiler> of Compiler
// COMPILE_OUTPUT: import Program_Print (<Program_Print>)
// COMPILE_OUTPUT: file <Program_Print> of Program_Print
// COMPILE_OUTPUT: import Util (Util.jai)
// COMPILE_OUTPUT: file Util.jai of Util
// COMPILE_OUTPUT: import String (<String>)
// COMPILE_OUTPUT: file <String> of String
// COMPILE_OUTPUT: file compiler_messages.jai of the program
// COMPILE_OUTPUT: file message_part.jai of the program
// COMPILE_OUTPUT: phase ALL_SOURCE_CODE_PARSED
// COMPILE_OUTPUT: declared from_part in message_part.jai
// COMPILE_OUTPUT: declared limit in compiler_messages.jai: 3 * 4 : s64
// COMPILE_OUTPUT: declared greeting in compiler_messages.jai: #run describe(limit + 1) : string [describe -> describe in Util.jai] [limit -> limit in compiler_messages.jai]
// COMPILE_OUTPUT: declared base_name in compiler_messages.jai
// COMPILE_OUTPUT: declared compiler_get_nodes_of in compiler_messages.jai
// COMPILE_OUTPUT: declared main in compiler_messages.jai
// COMPILE_OUTPUT: phase TYPECHECKED_ALL_WE_CAN
// COMPILE_OUTPUT: phase ALL_TARGET_CODE_BUILT
// COMPILE_OUTPUT: phase PRE_WRITE_EXECUTABLE (an object file: true, failed: false)
// COMPILE_OUTPUT: phase POST_WRITE_EXECUTABLE (an object file: true, failed: false)
// COMPILE_OUTPUT: complete
#import "Basic";
#import "Compiler";
#import "Program_Print";
#import "Util";
#import "String";
#load "modules/message_part.jai";

limit :: 3 * 4;
greeting :: #run describe(limit + 1);

base_name :: (path: string) -> string #compiler { return path_filename(path); }

#run,stallable {
    w := get_current_workspace();
    compiler_begin_intercept(w);
    while true {
        message := compiler_wait_for_message();
        if message.kind == {
            case .IMPORT;
                im := cast(*Message_Import) message;
                print("import % (%)\n", im.module_name, base_name(im.fully_pathed_filename));
            case .FILE;
                f := cast(*Message_File) message;
                print("file % of %\n", base_name(f.fully_pathed_filename),
                      ifx f.enclosing_import then f.enclosing_import.module_name else "the program");
            case .TYPECHECKED;
                tc := cast(*Message_Typechecked) message;
                for tc.declarations {
                    decl := it.expression;
                    if decl.enclosing_load && decl.enclosing_load.enclosing_import  continue;  // (the modules')
                    print("declared % in %", decl.name, base_name(decl.enclosing_load.fully_pathed_filename));
                    value := decl.expression;
                    if value && value.kind != .PROCEDURE_HEADER {
                        print(": % : %", expression_to_string(value), cast(Type) value.type);
                        _, all := compiler_get_nodes_of(value);
                        for all  if it.kind == .IDENT {
                            r := (cast(*Code_Ident) it).resolved_declaration;
                            if r  print(" [% -> % in %]", (cast(*Code_Ident) it).name, r.name, base_name(r.enclosing_load.fully_pathed_filename));
                        }
                    }
                    print("\n");
                }
            case .PHASE;
                phase := cast(*Message_Phase) message;
                print("phase %", phase.phase);
                if phase.phase == .PRE_WRITE_EXECUTABLE || phase.phase == .POST_WRITE_EXECUTABLE
                    print(" (an object file: %, failed: %)", ends_with(phase.executable_name, ".o"), phase.executable_write_failed);
                print("\n");
            case .COMPLETE;
                print("complete\n");
                break;
        }
    }
    compiler_end_intercept(w);
}

// The nodes under `node` (get_children, recursively).
compiler_get_nodes_of :: (node: *Code_Node) -> *Code_Node, [] *Code_Node #compiler {
    all: [..] *Code_Node;
    add :: (n: *Code_Node, all: *[..] *Code_Node) {
        array_add(all, n);
        for get_children(n)  add(it, all);
    }
    add(node, *all);
    return node, all;
}

main :: () {
    print("% %\n", greeting, from_part(2));
}
