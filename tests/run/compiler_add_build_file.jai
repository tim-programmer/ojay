// add_build_file and add_build_string into the current workspace: from a
// plain top-level #run (compiled right after it) and from a message loop
// (compiled before the next message, which reports the new file and the
// module it imports). The added files' #import / #load work as in any file.
// COMPILE_OUTPUT: generated = 5
// COMPILE_OUTPUT: import Hash_Table
// COMPILE_OUTPUT: file Hash_Table (in Hash_Table: true)
// COMPILE_OUTPUT: file build_file_loop_part.jai (in Hash_Table: false)
// COMPILE_OUTPUT: declared looked_up
#import "Basic";
#import "Compiler";

#run add_build_file("modules/build_file_part.jai");
#run add_build_string("generated :: 5;");
#run print("generated = %\n", generated);

#run,stallable {
    w := get_current_workspace();
    compiler_begin_intercept(w);
    added := false;
    while true {
        message := compiler_wait_for_message();
        if message.kind == {
            case .IMPORT;
                if added  print("import %\n", (cast(*Message_Import) message).module_name);
            case .FILE;
                f := cast(*Message_File) message;
                if added {
                    name := f.fully_pathed_filename;
                    while name.count && find_slash(name)  name = advance_past_slash(name);
                    print("file % (in Hash_Table: %)\n", ifx name == "<Hash_Table>" then "Hash_Table" else name,
                          f.enclosing_import != null);
                }
            case .TYPECHECKED;
                if added {
                    for (cast(*Message_Typechecked) message).declarations {
                        decl := it.expression;
                        if decl.enclosing_load && decl.enclosing_load.enclosing_import  continue;
                        print("declared %\n", decl.name);
                    }
                }
            case .PHASE;
                if !added && (cast(*Message_Phase) message).phase == .TYPECHECKED_ALL_WE_CAN {
                    added = true;
                    add_build_file("modules/build_file_loop_part.jai");
                }
            case .COMPLETE;
                break;
        }
    }
    compiler_end_intercept(w);
}

find_slash :: (s: string) -> bool #compiler {
    for 0..s.count - 1  if s[it] == #char "/"  return true;
    return false;
}
advance_past_slash :: (s: string) -> string #compiler {
    r := s;
    while r.count && r[0] != #char "/"  { r.data += 1; r.count -= 1; }
    r.data += 1;
    r.count -= 1;
    return r;
}

main :: () {
    print("%\n", shout("hello"));
    print("part_value = %\n", part_value());
    print("generated = %\n", generated);
    print("looked_up = %\n", looked_up());
}
