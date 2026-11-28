// ERROR: compiler_get_code: a Code_Procedure_Header without a body (body_or_null) that is not .FOREIGN
#import "Basic";
#import "Compiler";
bad :: () -> Code #compiler {
    root := cast(*Code_Procedure_Header) compiler_get_nodes(#code (x: int) -> int { return x; });
    root.body_or_null = null;
    return compiler_get_code(root);
}
main :: () { f := #insert #run bad(); }
