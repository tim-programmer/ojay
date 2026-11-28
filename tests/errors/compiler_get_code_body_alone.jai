// ERROR: compiler_get_code: a Code_Procedure_Body outside a Code_Procedure_Header
#import "Basic";
#import "Compiler";
bad :: () -> Code #compiler {
    root := cast(*Code_Procedure_Header) compiler_get_nodes(#code (x: int) -> int { return x; });
    return compiler_get_code(root.body_or_null);
}
main :: () { f := #insert #run bad(); }
