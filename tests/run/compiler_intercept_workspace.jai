// Intercepting a workspace from the program that made it: a plain #run
// creates a workspace, adds a file to it and reads its messages, which come
// as the workspace is compiled. For each @export procedure it adds a
// #program_export wrapper to the workspace (add_build_string while
// intercepting); the main program links with the workspace's object and
// calls them. The Type_Infos in the messages are the compiler's own, so they
// compare equal to the metaprogram's (type_info(s32)).
// LINK_OBJECT: compiler_intercept_workspace_lib
// COMPILE_OUTPUT: message IMPORT (workspace 2): Basic
// COMPILE_OUTPUT: phase ALL_SOURCE_CODE_PARSED
// COMPILE_OUTPUT: declared Pair: struct with left: s32, right: float32
// COMPILE_OUTPUT: declared Mode
// COMPILE_OUTPUT: declared double_it (s32) -> s32 [export], takes an s32: true
// COMPILE_OUTPUT: declared triple_it (s32) -> s32 [export], takes an s32: true
// COMPILE_OUTPUT: declared not_exported (s32) -> s32 [], takes an s32: true
// COMPILE_OUTPUT: phase TYPECHECKED_ALL_WE_CAN
// COMPILE_OUTPUT: declared lib_double_it (s32) -> s32 #c_call [], takes an s32: true
// COMPILE_OUTPUT: declared lib_triple_it (s32) -> s32 #c_call [], takes an s32: true
// COMPILE_OUTPUT: phase TYPECHECKED_ALL_WE_CAN
// COMPILE_OUTPUT: phase ALL_TARGET_CODE_BUILT
// COMPILE_OUTPUT: phase PRE_WRITE_EXECUTABLE
// COMPILE_OUTPUT: phase POST_WRITE_EXECUTABLE (compiler_intercept_workspace_lib, failed: false)
// COMPILE_OUTPUT: complete (workspace 2, error_code 0)
// COMPILE_OUTPUT: after the loop, back in workspace 1
#import "Basic";
#import "Compiler";

lib_double_it :: (x: s32) -> s32 #foreign;
lib_triple_it :: (x: s32) -> s32 #foreign;

#run {
    w := compiler_create_workspace("Intercepted");
    options := get_build_options(w);
    options.output_executable_name = "compiler_intercept_workspace_lib";
    set_build_options(options, w);
    compiler_begin_intercept(w);
    add_build_file("modules/intercepted_part.jai", w);
    exports: [..] string;
    added := false;
    while true {
        message := compiler_wait_for_message();
        assert(message.workspace == w);
        if message.kind == {
            case .IMPORT;
                print("message IMPORT (workspace %): %\n", message.workspace, (cast(*Message_Import) message).module_name);
            case .TYPECHECKED;
                for (cast(*Message_Typechecked) message).declarations {
                    decl := it.expression;
                    if decl.enclosing_load && decl.enclosing_load.enclosing_import  continue;  // (Basic's)
                    if decl.expression.kind == .STRUCT {
                        info := (cast(*Code_Struct) decl.expression).defined_type;
                        print("declared %: struct with %: %, %: %\n", decl.name, info.members[0].name,
                              cast(Type) info.members[0].type, info.members[1].name, cast(Type) info.members[1].type);
                        continue;
                    }
                    if decl.expression.kind != .PROCEDURE_HEADER {
                        print("declared %\n", decl.name);
                        continue;
                    }
                    notes: [..] string;
                    for decl.notes  array_add(*notes, it.text);
                    proc := cast(*Type_Info_Procedure) decl.type;
                    print("declared % % %, takes an s32: %\n", decl.name, cast(Type) decl.type, notes,
                          proc.argument_types[0] == type_info(s32));
                    for decl.notes  if it.text == "export"  array_add(*exports, decl.name);
                }
            case .PHASE;
                phase := cast(*Message_Phase) message;
                if phase.phase == .POST_WRITE_EXECUTABLE {
                    name := phase.executable_name;
                    while name.count && contains_slash(name)  name = after_slash(name);
                    print("phase % (%, failed: %)\n", phase.phase, path_without_extension(name),
                          phase.executable_write_failed);
                } else {
                    print("phase %\n", phase.phase);
                }
                if !added && phase.phase == .TYPECHECKED_ALL_WE_CAN {
                    added = true;
                    for exports {
                        add_build_string(tprint("lib_% :: (x: s32) -> s32 #c_call #program_export \"lib_%\" { push_context .{} { return %(x); } }",
                                                it, it, it), w);
                    }
                }
            case .COMPLETE;
                print("complete (workspace %, error_code %)\n", message.workspace,
                      (cast(*Message_Complete) message).error_code);
                break;
        }
    }
    compiler_end_intercept(w);
    print("after the loop, back in workspace %\n", get_current_workspace());
}

contains_slash :: (s: string) -> bool #compiler {
    for 0..s.count - 1  if s[it] == #char "/"  return true;
    return false;
}
after_slash :: (s: string) -> string #compiler {
    r := s;
    while r.count && r[0] != #char "/"  { r.data += 1; r.count -= 1; }
    r.data += 1;
    r.count -= 1;
    return r;
}
path_without_extension :: (s: string) -> string #compiler {
    r := s;
    while r.count && r[r.count - 1] != #char "."  r.count -= 1;
    if r.count  r.count -= 1;
    return r;
}

main :: () {
    print("%\n", lib_double_it(21));
    print("%\n", lib_triple_it(5));
}
