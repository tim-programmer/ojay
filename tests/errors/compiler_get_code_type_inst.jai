// ERROR: compiler_get_code: a Code_Type_Instantiation without POINTER, ARRAY_VIEW, ARRAY_FIXED, ARRAY_DYNAMIC or PROCEDURE
#import "Basic";
#import "Compiler";
bad :: () -> Code #compiler {
    root := compiler_get_nodes(#code { a: [3] int; });
    d := cast(*Code_Declaration) (cast(*Code_Block) root).statements[0];
    (cast(*Code_Type_Instantiation) d.type_inst).inst_flags = 0;
    return compiler_get_code(root);
}
main :: () { #insert #run bad(); }
